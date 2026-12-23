/* pc_walk_core.h -- what the scene walk still visits, as PC data (work/maps/pc-game-blueprint.md, P3; track R1c).
 *
 * The PS3 kept the placed objects of the city as streams of small opcodes ("skip 40 bytes if this box is hidden") that
 * a job walked again for every view of every frame: 43 + 39 jobs, 5 views, up to 2,500 box tests in one of them, all to
 * find the same static objects. The city now draws those by itself (pc_city.h). What is left is read ONCE into the
 * arrays here when an object streams in, and leaves them when it streams out:
 *
 *   object    one placed thing: its record in the game's list (72 bytes, kept to see a change), its clusters
 *   cluster   the draws that share one bounding box and one set of conditions (detail level, sphere, group, facing)
 *   item      one draw: the entry and the instance the render list job wants, and the material's bucket
 *   visit     the clusters with at least one draw the city does NOT make: world bounds in arrays, four to a SIMD step
 *
 * A view then is one pass over `visit`. A cluster whose draws are all the city's is not in it: no visit, no test.
 *
 * Everything here is plain C on host memory; guest bytes come through a read function, so the unit test
 * (tools/tests/pc_walk) runs it on recorded frames. One thread (the game's main thread).
 */
#ifndef PC_WALK_CORE_H
#define PC_WALK_CORE_H

#include <float.h>
#include <math.h>
#include <smmintrin.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define PW_REC_BYTES   72u
#define PW_BUCKETS     248u
#define PW_BANDS       7u
#define PW_MAX_PLANES  16u
#define PW_UNBOUNDED   1.0e15f      /* half extent of a draw without a box: its square still fits a float */
#define PW_FAR         1.0e12f      /* a coordinate past this is no place in the game: the bounds are not trusted */

typedef const uint8_t* (*pw_read_fn)(void* user, uint32_t ea, uint32_t n);          /* NULL = not readable */
typedef int (*pw_owns_fn)(uint32_t entry_ea, uint32_t pass);                        /* pc_city_owns */

enum { PW_OK = 0, PW_BAD_OP, PW_BAD_READ, PW_BAD_JUMP, PW_BAD_BUCKET, PW_BAD_DEPTH, PW_BAD_SIZE, PW_NO_MEMORY, PW_REASONS };

/* ---- conditions --------------------------------------------------------------------------------------------------- */
enum { PW_LOD, PW_SPHERE, PW_GROUP, PW_FACING };
typedef struct {
    uint8_t kind, band;             /* PW_LOD: inside the view's radius of this band; band 255: no distance, the group bit alone */
    int16_t group;                  /* PW_LOD: also this bit of the group mask must be set (-1: none) */
    float x, y, z, w;               /* the centre in the world (w: the sphere's radius squared); PW_FACING: the plane */
} pw_cond;

typedef struct { uint32_t entry, inst; uint8_t bucket, owned; uint16_t pad; } pw_item;

typedef struct {
    float c[3], e[3], s2;           /* world box: centre, half extent, its diagonal squared */
    uint32_t item0, ref0;           /* its items; its conditions: refs[ref0 ..], a condition's index << 1 | the answer wanted */
    uint16_t items, left;           /* left: the items the city does not draw, kept first */
    uint8_t refs, dead;
    int32_t visit;                  /* its place in the visit arrays, -1 = not in them */
} pw_cluster;

typedef struct { uint8_t rec[PW_REC_BYTES]; uint32_t at; uint32_t cl0, cls; uint32_t stamp; uint8_t live; } pw_object;

/* A block link the game may set or clear while the object stands (opcodes 15 and 18 test it for 0): its place and what it was. */
typedef struct { uint32_t ea, was, obj; } pw_link;

typedef struct {
    pw_object*  obj;   uint32_t objs, obj_cap;
    pw_cluster* cl;    uint32_t cls, cl_cap, cls_dead;
    pw_item*    item;  uint32_t items, item_cap;
    pw_cond*    cond;  uint32_t conds, cond_cap;
    uint32_t*   ref;   uint32_t refs, ref_cap;
    pw_link*    link;  uint32_t links, link_cap;
    /* the visit arrays, `visits` long, room for a multiple of 4 */
    float *vx, *vy, *vz, *ex, *ey, *ez, *s2;
    uint32_t* vcl;     uint32_t visits, visit_cap;
    uint32_t items_live, items_left;
    uint8_t* known;    uint32_t known_cap;      /* per view: the conditions already answered */
} pw_list;

static inline uint32_t pw_r32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline uint32_t pw_r16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
static inline float pw_rf(const uint8_t* p) { const uint32_t v = pw_r32(p); float f; memcpy(&f, &v, 4); return f; }
static inline int pw_sane(float f) { return f > -PW_FAR && f < PW_FAR; }            /* (false for a NaN) */

static int pw_room(void** a, uint32_t* cap, uint32_t want, size_t each)
{
    if (want <= *cap) return 1;
    uint32_t n = *cap ? *cap : 256u;
    while (n < want) { if (n > 0x40000000u) return 0; n *= 2u; }
    void* p = realloc(*a, (size_t)n * each);
    if (!p) return 0;
    *a = p; *cap = n;
    return 1;
}

static void pw_list_free(pw_list* L)
{
    free(L->obj); free(L->cl); free(L->item); free(L->cond); free(L->ref); free(L->link);
    free(L->vx); free(L->vcl); free(L->known);
    memset(L, 0, sizeof *L);
}

/* ---- the visit arrays --------------------------------------------------------------------------------------------- */
static int pw_visit_room(pw_list* L, uint32_t want)
{
    if (want <= L->visit_cap) return 1;
    uint32_t n = L->visit_cap ? L->visit_cap : 256u;
    while (n < want) { if (n > 0x4000000u) return 0; n *= 2u; }
    float* f = (float*)malloc((size_t)n * 7u * sizeof(float));
    uint32_t* v = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
    if (!f || !v) { free(f); free(v); return 0; }
    float** const at[7] = { &L->vx, &L->vy, &L->vz, &L->ex, &L->ey, &L->ez, &L->s2 };
    float* const old = L->vx;                                   /* (one block: vx is its start) */
    for (int k = 0; k < 7; k++) {
        if (L->visits) memcpy(f + (size_t)n * (size_t)k, *at[k], L->visits * sizeof(float));
        *at[k] = f + (size_t)n * (size_t)k;
    }
    if (L->visits) memcpy(v, L->vcl, L->visits * sizeof(uint32_t));
    free(old); free(L->vcl);
    L->vcl = v; L->visit_cap = n;
    return 1;
}
static void pw_visit_out(pw_list* L, pw_cluster* c)
{
    if (c->visit < 0) return;
    const uint32_t i = (uint32_t)c->visit, z = --L->visits;
    if (i != z) {
        L->vx[i] = L->vx[z]; L->vy[i] = L->vy[z]; L->vz[i] = L->vz[z];
        L->ex[i] = L->ex[z]; L->ey[i] = L->ey[z]; L->ez[i] = L->ez[z]; L->s2[i] = L->s2[z];
        L->vcl[i] = L->vcl[z];
        L->cl[L->vcl[i]].visit = (int32_t)i;
    }
    c->visit = -1;
}
static int pw_visit_in(pw_list* L, uint32_t cl)
{
    pw_cluster* c = &L->cl[cl];
    if (c->visit >= 0) return 1;
    if (!pw_visit_room(L, L->visits + 1u)) return 0;
    const uint32_t i = L->visits++;
    L->vx[i] = c->c[0]; L->vy[i] = c->c[1]; L->vz[i] = c->c[2];
    L->ex[i] = c->e[0]; L->ey[i] = c->e[1]; L->ez[i] = c->e[2]; L->s2[i] = c->s2;
    L->vcl[i] = cl;
    c->visit = (int32_t)i;
    return 1;
}

/* who draws a cluster's items now; the ones left come first. 0 = no memory */
static int pw_cluster_owners(pw_list* L, uint32_t cl, pw_owns_fn owns, uint32_t pass)
{
    pw_cluster* c = &L->cl[cl];
    pw_item* a = L->item + c->item0;
    uint32_t left = 0;
    for (uint32_t i = 0; i < c->items; i++) {
        pw_item it = a[i];
        it.owned = owns && owns(it.entry, pass) ? 1 : 0;
        a[i] = it;
        if (!it.owned) { a[i] = a[left]; a[left++] = it; }
    }
    L->items_left = L->items_left - c->left + left;
    c->left = (uint16_t)left;
    if (!left) { pw_visit_out(L, c); return 1; }
    return pw_visit_in(L, cl);
}

/* ---- reading an object's stream ------------------------------------------------------------------------------------ */
typedef struct { float r[4][3]; } pw_xform;             /* p' = p.x r0 + p.y r1 + p.z r2 + r3 */
typedef struct { float c[3], e[3]; int bound; } pw_box;
enum { PW_MAX_COND = 24, PW_MAX_DEPTH = 24, PW_MAX_SCOPE = 24, PW_MAX_OPS = 200000 };
typedef struct {
    pw_list* L;
    pw_read_fn read; void* user;
    int err;
    int lenient;                    /* the unit test: a stream that was not recorded is left out, not an error */
    uint32_t missing, ops, cond_first;
    uint32_t bad_ea, bad_op;
    uint32_t chain[PW_MAX_COND]; uint32_t nchain;       /* the conditions in force */
} pw_reader;

static void pw_transform(const pw_xform* X, const float p[3], float out[3])
{
    for (int k = 0; k < 3; k++) out[k] = p[0] * X->r[0][k] + p[1] * X->r[1][k] + p[2] * X->r[2][k] + X->r[3][k];
}
/* the local box a record packs into 8 bytes: shift, signed centre; shift, extent */
static void pw_box_at(const uint8_t* p, const pw_xform* X, pw_box* b)
{
    const uint32_t s0 = p[0] & 63u, s1 = p[4] & 63u;
    float c[3], e[3];
    for (int k = 0; k < 3; k++) {
        c[k] = s0 > 31 ? 0.f : (float)(int32_t)((uint32_t)(int32_t)(int8_t)p[1 + k] << s0);
        e[k] = s1 > 31 ? 0.f : (float)(int32_t)((uint32_t)p[5 + k] << s1);
    }
    pw_transform(X, c, b->c);
    b->bound = 1;
    for (int k = 0; k < 3; k++) {
        b->e[k] = fabsf(e[0] * X->r[0][k]) + fabsf(e[1] * X->r[1][k]) + fabsf(e[2] * X->r[2][k]);
        if (!pw_sane(b->c[k]) || !pw_sane(b->e[k])) b->bound = 0;                   /* not trusted: never culled */
    }
}
static void pw_compose(const pw_xform* P, const uint8_t* r, pw_xform* out)          /* r: 3x4 words, rows then translation */
{
    float m[4][3];
    for (int i = 0; i < 4; i++) for (int k = 0; k < 3; k++) m[i][k] = pw_rf(r + 12 * i + 4 * k);
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 3; k++)
            out->r[i][k] = m[i][0] * P->r[0][k] + m[i][1] * P->r[1][k] + m[i][2] * P->r[2][k] + (i == 3 ? P->r[3][k] : 0.f);
}

static uint32_t pw_cond_make(pw_reader* R, const pw_cond* c)        /* its index; the same one again within an object */
{
    pw_list* L = R->L;
    for (uint32_t i = L->conds; i > R->cond_first && L->conds - i < 64u; i--)
        if (!memcmp(&L->cond[i - 1u], c, sizeof *c)) return i - 1u;
    if (!pw_room((void**)&L->cond, &L->cond_cap, L->conds + 1u, sizeof *L->cond)) { R->err = PW_NO_MEMORY; return 0; }
    L->cond[L->conds] = *c;
    return L->conds++;
}
static void pw_need(pw_reader* R, uint32_t cond, int wanted)
{
    if (R->nchain >= PW_MAX_COND) { R->err = PW_BAD_DEPTH; return; }
    R->chain[R->nchain++] = cond << 1 | (uint32_t)(wanted != 0);
}
static uint32_t pw_lod_cond(pw_reader* R, const pw_xform* X, const float local[3], uint32_t band, int always, int group)
{
    pw_cond c; memset(&c, 0, sizeof c);
    float w[3];
    pw_transform(X, local, w);
    c.kind = PW_LOD; c.band = always ? 255 : (uint8_t)(band > 6u ? 6u : band); c.group = (int16_t)group;
    if (!always) { c.x = w[0]; c.y = w[1]; c.z = w[2]; }
    return pw_cond_make(R, &c);
}
static void pw_centre16(const uint8_t* r, float c[3])
{
    for (int k = 0; k < 3; k++) c[k] = 4.f * (float)(int16_t)pw_r16(r + 2 + 2 * k);
}
/* a plane of the local space in the world, for the facing test; 0 = none can be made (then it always faces) */
static int pw_plane(const pw_xform* X, const float n[3], float d, pw_cond* out)
{
    double a[3][3], v[3], len = 0.0, off = (double)d;
    for (int i = 0; i < 3; i++) for (int k = 0; k < 3; k++) a[i][k] = (double)X->r[i][k];
    const double c00 = a[1][1] * a[2][2] - a[1][2] * a[2][1], c01 = a[1][2] * a[2][0] - a[1][0] * a[2][2], c02 = a[1][0] * a[2][1] - a[1][1] * a[2][0];
    const double det = a[0][0] * c00 + a[0][1] * c01 + a[0][2] * c02;
    if (!(fabs(det) > 1e-18) || !(fabs(det) < 1e30)) return 0;
    const double inv[3][3] = {
        { c00 / det, (a[0][2] * a[2][1] - a[0][1] * a[2][2]) / det, (a[0][1] * a[1][2] - a[0][2] * a[1][1]) / det },
        { c01 / det, (a[0][0] * a[2][2] - a[0][2] * a[2][0]) / det, (a[0][2] * a[1][0] - a[0][0] * a[1][2]) / det },
        { c02 / det, (a[0][1] * a[2][0] - a[0][0] * a[2][1]) / det, (a[0][0] * a[1][1] - a[0][1] * a[1][0]) / det } };
    for (int i = 0; i < 3; i++) {
        v[i] = inv[i][0] * (double)n[0] + inv[i][1] * (double)n[1] + inv[i][2] * (double)n[2];
        len += v[i] * v[i]; off += v[i] * (double)X->r[3][i];
    }
    if (!(len > 1e-30) || !(len < 1e30)) return 0;
    len = sqrt(len);
    out->x = (float)(v[0] / len); out->y = (float)(v[1] / len); out->z = (float)(v[2] / len); out->w = (float)(off / len);
    return pw_sane(out->w);
}

static void pw_link_note(pw_reader* R, uint32_t ea, uint32_t was)
{
    pw_list* L = R->L;
    if (!pw_room((void**)&L->link, &L->link_cap, L->links + 1u, sizeof *L->link)) { R->err = PW_NO_MEMORY; return; }
    const pw_link k = { ea, was, L->objs };
    L->link[L->links++] = k;
}

static int pw_cluster_open(pw_reader* R, const pw_box* b)
{
    pw_list* L = R->L;
    if (!pw_room((void**)&L->cl, &L->cl_cap, L->cls + 1u, sizeof *L->cl) ||
        !pw_room((void**)&L->ref, &L->ref_cap, L->refs + R->nchain, sizeof *L->ref)) { R->err = PW_NO_MEMORY; return 0; }
    pw_cluster* c = &L->cl[L->cls++];
    memset(c, 0, sizeof *c);
    c->visit = -1; c->item0 = L->items; c->ref0 = L->refs; c->refs = (uint8_t)R->nchain;
    memcpy(L->ref + L->refs, R->chain, R->nchain * sizeof *L->ref);
    L->refs += R->nchain;
    if (b->bound) { memcpy(c->c, b->c, sizeof c->c); memcpy(c->e, b->e, sizeof c->e); }
    else c->e[0] = c->e[1] = c->e[2] = PW_UNBOUNDED;
    c->s2 = 4.f * (c->e[0] * c->e[0] + c->e[1] * c->e[1] + c->e[2] * c->e[2]);
    return 1;
}

static const uint8_t pw_op_bytes[21] = { 4, 12, 16, 12, 16, 24, 24, 8, 8, 4, 24, 72, 20, 28, 28, 12, 8, 16, 8, 24, 8 };
static const uint8_t pw_op_reads[21] = { 4, 12, 16, 10, 16, 24, 24, 4, 1, 1, 24, 72, 20, 28, 28, 12, 8, 16, 8, 24, 1 };    /* the last one may be cut short */

static void pw_stream(pw_reader* R, uint32_t ea, uint32_t size, uint32_t lod, const pw_xform* X, const pw_box* box0,
                      uint32_t base, uint32_t inst, int depth);

/* a child stream under one more condition */
static void pw_child(pw_reader* R, uint32_t size, uint32_t ea, uint32_t lod, const pw_xform* X, const pw_box* b,
                     uint32_t base, uint32_t inst, int depth, int64_t cond, int wanted)
{
    if (!size || R->err) return;
    const uint32_t keep = R->nchain;
    if (cond >= 0) pw_need(R, (uint32_t)cond, wanted);
    if (!R->err) pw_stream(R, ea, size, lod, X, b, base, inst, depth + 1);
    R->nchain = keep;
}

/* One stream of the game's opcodes (engine/libs/spurs/native_jobs/job210.c walk() has the original's rules). A hidden
 * box or a failed distance test skips bytes there; here those bytes are a scope: what lies in it gets the box or the
 * condition. */
static void pw_stream(pw_reader* R, uint32_t ea, uint32_t size, uint32_t lod, const pw_xform* X, const pw_box* box0,
                      uint32_t base, uint32_t inst, int depth)
{
    if (R->err) return;
    if (depth > PW_MAX_DEPTH) { R->err = PW_BAD_DEPTH; return; }
    if (size > 0x4000u) { R->err = PW_BAD_SIZE; R->bad_ea = ea; return; }
    const uint8_t* const p = R->read(R->user, ea, size);
    if (!p) { if (R->lenient) R->missing++; else { R->err = PW_BAD_READ; R->bad_ea = ea; } return; }
    struct { uint32_t end, chain; pw_box box; } scope[PW_MAX_SCOPE];
    uint32_t scopes = 0;
    pw_box box = *box0;
    pw_list* const L = R->L;
    int open = 0;                                       /* the last cluster still takes items */
    for (uint32_t o = 0; o < size && !R->err; ) {
        while (scopes && o >= scope[scopes - 1u].end) { scopes--; box = scope[scopes].box; R->nchain = scope[scopes].chain; open = 0; }
        const uint8_t* const r = p + o;
        const uint32_t op = r[0];
        if (++R->ops > PW_MAX_OPS) { R->err = PW_BAD_SIZE; return; }
        if (op > 20u) { R->err = PW_BAD_OP; R->bad_op = op; R->bad_ea = ea + o; return; }
        if (size - o < pw_op_reads[op]) { R->err = PW_BAD_SIZE; R->bad_ea = ea + o; return; }
        uint32_t skip = 0;                              /* the scope this record opens, in bytes after it */
        switch (op) {
        case 0: {
            const uint32_t h = pw_r16(r + 2);
            /* a jump inside its scope is only a jump; one out of it is an "else" the game's data does not have */
            if (h < 4u || (scopes && o + h > scope[scopes - 1u].end)) { R->err = PW_BAD_JUMP; R->bad_ea = ea + o; return; }
            o += h;
            continue;
        }
        case 1:
            skip = pw_r16(r + 2);
            break;
        case 2: {
            pw_box b;
            pw_box_at(r + 4, X, &b);
            pw_child(R, pw_r16(r + 2), pw_r32(r + 12), lod, X, &b, base, inst, depth, -1, 0);
            open = 0;
            break;
        }
        case 3: skip = pw_r16(r + 8); break;
        case 17: skip = pw_r16(r + 2); break;
        case 4: case 5: case 6: case 12: case 13: case 14: {
            const int packed = op <= 6u;
            float c[3];
            if (packed) pw_centre16(r, c); else for (int k = 0; k < 3; k++) c[k] = pw_rf(r + 8 + 4 * k);
            const uint32_t b = r[1];
            const int group = op == 6u ? r[22] : op == 14u ? r[26] : -1;
            const int always = !(lod > b);
            const int64_t cond = always && group < 0 ? -1 : (int64_t)pw_lod_cond(R, X, c, b, always, group);
            if (R->err) return;
            pw_child(R, packed ? pw_r16(r + 8) : pw_r16(r + 2), packed ? pw_r32(r + 12) : pw_r32(r + 4), lod > b ? b : lod, X, &box, base, inst, depth, cond, 1);
            if (cond >= 0 && op != 4u && op != 12u)
                pw_child(R, packed ? pw_r16(r + 20) : pw_r16(r + 24), packed ? pw_r32(r + 16) : pw_r32(r + 20), lod, X, &box, base, inst, depth, cond, 0);
            open = 0;
            break;
        }
        case 7: {
            if (r[1] >= PW_BUCKETS) { R->err = PW_BAD_BUCKET; R->bad_ea = ea + o; return; }
            if (!open || L->cl[L->cls - 1u].items == 0xFFFFu) { if (!pw_cluster_open(R, &box)) return; open = 1; }
            if (!pw_room((void**)&L->item, &L->item_cap, L->items + 1u, sizeof *L->item)) { R->err = PW_NO_MEMORY; return; }
            pw_item* it = &L->item[L->items++];
            memset(it, 0, sizeof *it);
            it->entry = base + (pw_r16(r + 2) << 4); it->inst = inst; it->bucket = r[1];
            L->cl[L->cls - 1u].items++;
            break;
        }
        case 10: {
            pw_cond c; memset(&c, 0, sizeof c);
            const float n[3] = { pw_rf(r + 8), pw_rf(r + 12), pw_rf(r + 16) };
            c.kind = PW_FACING; c.group = -1;
            const int64_t cond = pw_plane(X, n, pw_rf(r + 20), &c) ? (int64_t)pw_cond_make(R, &c) : -1;
            pw_child(R, pw_r16(r + 2), pw_r32(r + 4), lod, X, &box, base, inst, depth, cond, 1);
            open = 0;
            break;
        }
        case 11: {
            pw_xform M; pw_box b = box;
            pw_compose(X, r + 16, &M);
            if (r[1]) pw_box_at(r + 64, &M, &b);
            pw_child(R, pw_r16(r + 2), pw_r32(r + 4), lod, &M, &b, pw_r32(r + 8), pw_r32(r + 12), depth, -1, 0);
            open = 0;
            break;
        }
        case 15: pw_link_note(R, ea + o + 8u, pw_r32(r + 8)); if (pw_r32(r + 8)) pw_child(R, 512, pw_r32(r + 8), 7, X, &box, base, inst, depth, -1, 0); open = 0; break;
        case 16: pw_child(R, pw_r16(r + 2), pw_r32(r + 4), 7, X, &box, base, inst, depth, -1, 0); open = 0; break;
        case 18: pw_link_note(R, ea + o + 4u, pw_r32(r + 4)); if (pw_r32(r + 4)) pw_child(R, (uint32_t)r[1] * r[3] + 8u, pw_r32(r + 4), 7, X, &box, base, inst, depth, -1, 0); open = 0; break;
        case 19: {
            pw_cond c; memset(&c, 0, sizeof c);
            float l[3], w[3];
            pw_centre16(r, l); pw_transform(X, l, w);
            const float rad = pw_rf(r + 8);
            c.kind = PW_SPHERE; c.group = -1; c.x = w[0]; c.y = w[1]; c.z = w[2]; c.w = pw_sane(rad) ? rad * rad : FLT_MAX;
            const uint32_t cond = pw_cond_make(R, &c);
            pw_child(R, pw_r16(r + 20), pw_r32(r + 12), lod, X, &box, base, inst, depth, cond, 1);
            pw_child(R, pw_r16(r + 22), pw_r32(r + 16), lod, X, &box, base, inst, depth, cond, 0);
            open = 0;
            break;
        }
        default: break;                                 /* 8, 9, 20: nothing */
        }
        o += pw_op_bytes[op];
        if (op == 1u || op == 3u || op == 17u) {
            if (scopes == PW_MAX_SCOPE) { R->err = PW_BAD_DEPTH; return; }
            uint32_t end = o + skip;
            if (scopes && end > scope[scopes - 1u].end) { R->err = PW_BAD_JUMP; R->bad_ea = ea + o; return; }
            if (end > size) end = size;
            scope[scopes].end = end; scope[scopes].chain = R->nchain; scope[scopes].box = box;
            scopes++;
            open = 0;
            if (op == 1u) pw_box_at(r + 4, X, &box);
            else if (lod > r[1]) {
                float c[3];
                if (op == 3u) pw_centre16(r, c); else for (int k = 0; k < 3; k++) c[k] = pw_rf(r + 4 + 4 * k);
                const uint32_t cond = pw_lod_cond(R, X, c, r[1], 0, -1);
                if (!R->err) pw_need(R, cond, 1);
            }
        }
    }
    if (scopes) R->nchain = scope[0].chain;
}

/* ---- objects ------------------------------------------------------------------------------------------------------- */
static void pw_object_remove(pw_list* L, uint32_t obj)
{
    pw_object* o = &L->obj[obj];
    if (!o->live) return;
    for (uint32_t i = 0; i < o->cls; i++) {
        pw_cluster* c = &L->cl[o->cl0 + i];
        pw_visit_out(L, c);
        L->items_live -= c->items; L->items_left -= c->left;
        c->dead = 1; c->left = 0;
    }
    L->cls_dead += o->cls;
    o->live = 0;
}
/* the object whose 72-byte record is rec (at `at` in guest memory): read into the arrays. PW_OK, or why it cannot be:
 * then nothing of it is left behind */
static int pw_object_add(pw_list* L, const uint8_t* rec, uint32_t at, pw_read_fn read, void* user, pw_owns_fn owns, uint32_t pass,
                         uint32_t stamp, int lenient, pw_reader* why)
{
    static const pw_xform kOne = { { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0, 0, 0 } } };
    pw_reader R; memset(&R, 0, sizeof R);
    R.L = L; R.read = read; R.user = user; R.lenient = lenient; R.cond_first = L->conds;
    const uint32_t cls = L->cls, items = L->items, conds = L->conds, refs = L->refs, links = L->links;
    pw_box none; memset(&none, 0, sizeof none);
    if (rec[0] != 11u) R.err = PW_BAD_OP, R.bad_op = rec[0];
    else {
        pw_xform M; pw_box b = none;
        pw_compose(&kOne, rec + 16, &M);
        if (rec[1]) pw_box_at(rec + 64, &M, &b);
        if (pw_r16(rec + 2)) pw_stream(&R, pw_r32(rec + 4), pw_r16(rec + 2), 7, &M, &b, pw_r32(rec + 8), pw_r32(rec + 12), 0);
    }
    if (!R.err && !pw_room((void**)&L->obj, &L->obj_cap, L->objs + 1u, sizeof *L->obj)) R.err = PW_NO_MEMORY;
    if (!R.err && !pw_visit_room(L, L->visits + (L->cls - cls))) R.err = PW_NO_MEMORY;
    if (why) *why = R;
    if (R.err) { L->cls = cls; L->items = items; L->conds = conds; L->refs = refs; L->links = links; return R.err; }
    pw_object* o = &L->obj[L->objs++];
    memcpy(o->rec, rec, PW_REC_BYTES);
    o->at = at; o->cl0 = cls; o->cls = L->cls - cls; o->stamp = stamp; o->live = 1;
    L->items_live += L->items - items;
    for (uint32_t c = cls; c < L->cls; c++) pw_cluster_owners(L, c, owns, pass);        /* (the room is there) */
    return PW_OK;
}

/* the same object read again: does it still say the same? (its streams lie in the game's memory; nothing tells when one is
 * written over). tmp: an empty list for the reading, emptied again */
static int pw_object_same(const pw_list* L, uint32_t obj, pw_list* tmp, pw_read_fn read, void* user)
{
    const pw_object* o = &L->obj[obj];
    tmp->objs = tmp->cls = tmp->items = tmp->conds = tmp->refs = tmp->links = tmp->visits = 0;
    tmp->items_live = tmp->items_left = tmp->cls_dead = 0;
    if (pw_object_add(tmp, o->rec, o->at, read, user, NULL, 0, 0, 0, NULL) != PW_OK || tmp->cls != o->cls) return 0;
    for (uint32_t i = 0; i < o->cls; i++) {
        const pw_cluster *a = &L->cl[o->cl0 + i], *b = &tmp->cl[i];
        if (a->items != b->items || a->refs != b->refs || memcmp(a->c, b->c, sizeof a->c) || memcmp(a->e, b->e, sizeof a->e)) return 0;
        for (uint32_t q = 0; q < a->refs; q++) {
            const uint32_t x = L->ref[a->ref0 + q], y = tmp->ref[b->ref0 + q];
            if ((x ^ y) & 1u || memcmp(&L->cond[x >> 1], &tmp->cond[y >> 1], sizeof(pw_cond))) return 0;
        }
        /* (the draws lie in another order once the city took some: compared as sums and products) */
        uint64_t sa = 0, sb = 0, ma = 0, mb = 0;
        for (uint32_t q = 0; q < a->items; q++) {
            const pw_item *x = &L->item[a->item0 + q], *y = &tmp->item[b->item0 + q];
            const uint64_t u = ((uint64_t)x->entry << 32 | x->inst) + x->bucket * 0x9E3779B97F4A7C15ull, v = ((uint64_t)y->entry << 32 | y->inst) + y->bucket * 0x9E3779B97F4A7C15ull;
            sa += u; sb += v; ma += u * u; mb += v * v;
        }
        if (sa != sb || ma != mb) return 0;
    }
    return 1;
}

/* the dead objects' places given back; moved (may be NULL, room for objs): each object's new number, 0xFFFFFFFF = gone.
 * 0 = no memory: the list stays as it is, only bigger */
static int pw_list_compact(pw_list* L, uint32_t* moved)
{
    pw_list N; memset(&N, 0, sizeof N);
    uint32_t objs = 0, cls = 0, items = 0, refs = 0;
    for (uint32_t i = 0; i < L->objs; i++) {
        const pw_object* o = &L->obj[i];
        if (!o->live) continue;
        objs++; cls += o->cls;
        for (uint32_t k = 0; k < o->cls; k++) { items += L->cl[o->cl0 + k].items; refs += L->cl[o->cl0 + k].refs; }
    }
    uint32_t* const map = (uint32_t*)malloc(((size_t)L->conds + 1u) * sizeof(uint32_t));
    uint32_t* const to = (uint32_t*)malloc(((size_t)L->objs + 1u) * sizeof(uint32_t));
    if (!map || !to || !pw_room((void**)&N.link, &N.link_cap, L->links, sizeof *N.link) || !pw_room((void**)&N.obj, &N.obj_cap, objs, sizeof *N.obj) || !pw_room((void**)&N.cl, &N.cl_cap, cls, sizeof *N.cl) ||
        !pw_room((void**)&N.item, &N.item_cap, items, sizeof *N.item) || !pw_room((void**)&N.ref, &N.ref_cap, refs, sizeof *N.ref) ||
        !pw_room((void**)&N.cond, &N.cond_cap, L->conds, sizeof *N.cond) || !pw_visit_room(&N, cls)) {
        free(map); free(to); pw_list_free(&N);
        return 0;
    }
    memset(map, 0xFF, ((size_t)L->conds + 1u) * sizeof(uint32_t));
    for (uint32_t i = 0; i < L->objs; i++) {
        const pw_object* o = &L->obj[i];
        to[i] = o->live ? N.objs : 0xFFFFFFFFu;
        if (moved) moved[i] = to[i];
        if (!o->live) continue;
        pw_object* n = &N.obj[N.objs++];
        *n = *o; n->cl0 = N.cls;
        for (uint32_t k = 0; k < o->cls; k++) {
            const pw_cluster* c = &L->cl[o->cl0 + k];
            pw_cluster* d = &N.cl[N.cls];
            *d = *c; d->visit = -1; d->item0 = N.items; d->ref0 = N.refs;
            memcpy(N.item + N.items, L->item + c->item0, c->items * sizeof *N.item); N.items += c->items;
            for (uint32_t q = 0; q < c->refs; q++) {
                const uint32_t v = L->ref[c->ref0 + q], id = v >> 1;
                if (map[id] == 0xFFFFFFFFu) { map[id] = N.conds; N.cond[N.conds++] = L->cond[id]; }
                N.ref[N.refs++] = map[id] << 1 | (v & 1u);
            }
            N.cls++;
            if (d->left) pw_visit_in(&N, N.cls - 1u);
        }
    }
    for (uint32_t i = 0; i < L->links; i++)
        if (to[L->link[i].obj] != 0xFFFFFFFFu) { pw_link k = L->link[i]; k.obj = to[k.obj]; N.link[N.links++] = k; }
    N.items_live = L->items_live; N.items_left = L->items_left;
    N.known = L->known; N.known_cap = L->known_cap; L->known = NULL;
    free(map); free(to);
    pw_list_free(L);
    *L = N;
    return 1;
}

/* ---- a view -------------------------------------------------------------------------------------------------------- */
typedef struct {
    float cam[3], hscale;               /* heights count this much in a distance */
    float minsize2, ratio;              /* hidden: diagonal^2 < minsize2, or distance^2 * ratio > diagonal^2 */
    int clip; float clipz;              /* what lies under this height is cut off */
    int facing;                         /* one-sided parts seen from behind are left out */
    float radius2[PW_BANDS];            /* the detail bands' radii, squared (FLT_MAX: no end) */
    uint32_t group[8];                  /* the group mask: bit g = group[g >> 5] >> (g & 31) & 1 */
    uint32_t planes; float plane[PW_MAX_PLANES][4];     /* outside: n . corner < d for every corner */
} pw_view;

/* the game's 32-byte group mask: two 128-bit numbers, big-endian */
static void pw_view_groups(pw_view* v, const uint8_t m[32])
{
    for (uint32_t g = 0; g < 256u; g++) {
        if (!(g & 31u)) v->group[g >> 5] = 0;
        v->group[g >> 5] |= (uint32_t)(m[16u * (g >> 7) + 15u - ((g & 127u) >> 3)] >> (g & 7u) & 1u) << (g & 31u);
    }
}
static float pw_square(float r) { return r > 0.f && r < 1.8e19f ? r * r : r > 0.f ? FLT_MAX : 0.f; }     /* (a NaN: 0) */

static int pw_cond_true(const pw_cond* c, const pw_view* v)
{
    if (c->kind == PW_FACING) return !(v->facing && c->x * v->cam[0] + c->y * v->cam[1] + c->z * v->cam[2] < c->w);
    if (c->group >= 0 && !(v->group[(c->group >> 5) & 7] >> (c->group & 31) & 1u)) return 0;
    if (c->kind == PW_LOD && c->band == 255) return 1;
    const float dx = c->x - v->cam[0], dy = c->y - v->cam[1], dz = (c->z - v->cam[2]) * v->hscale;
    const float d2 = dx * dx + dy * dy + dz * dz, r2 = c->kind == PW_SPHERE ? c->w : v->radius2[c->band];
    return r2 >= FLT_MAX || r2 > d2;
}

/* where a view's draws gather: one growing array, sorted by bucket at the end */
typedef struct { uint32_t* entry; uint32_t* inst; uint8_t* bucket; uint32_t n, cap; } pw_out;
static int pw_out_room(pw_out* o, uint32_t want)
{
    if (want <= o->cap) return 1;
    uint32_t n = o->cap ? o->cap : 4096u;
    while (n < want) { if (n > 0x4000000u) return 0; n *= 2u; }
    uint32_t* a = (uint32_t*)realloc(o->entry, (size_t)n * 4u); if (a) o->entry = a;
    uint32_t* b = (uint32_t*)realloc(o->inst, (size_t)n * 4u); if (b) o->inst = b;
    uint8_t* c = (uint8_t*)realloc(o->bucket, n); if (c) o->bucket = c;
    if (!a || !b || !c) return 0;
    o->cap = n;
    return 1;
}

typedef struct { uint32_t tested, passed, items; } pw_counts;

/* four boxes against the view: the bits of the ones that may be seen. A comparison with a NaN is false, so a box or a
 * view that holds one is drawn, never lost. */
static inline int pw_test4(const pw_view* v, __m128 x, __m128 y, __m128 z, __m128 ex, __m128 ey, __m128 ez, __m128 s2)
{
    const __m128 half = _mm_set1_ps(0.5f), sign = _mm_set1_ps(-0.f);
    __m128 out = _mm_setzero_ps();
    if (v->clip) {
        const __m128 floor_ = _mm_set1_ps(v->clipz), top = _mm_add_ps(z, ez);
        __m128 low = _mm_sub_ps(z, ez);
        out = _mm_cmplt_ps(top, floor_);
        const __m128 cut = _mm_cmplt_ps(low, floor_);
        low = _mm_blendv_ps(low, floor_, cut);
        z = _mm_blendv_ps(z, _mm_mul_ps(_mm_add_ps(top, low), half), cut);
        const __m128 ez2 = _mm_mul_ps(_mm_sub_ps(top, low), half);
        s2 = _mm_blendv_ps(s2, _mm_mul_ps(_mm_set1_ps(4.f), _mm_add_ps(_mm_add_ps(_mm_mul_ps(ex, ex), _mm_mul_ps(ey, ey)), _mm_mul_ps(ez2, ez2))), cut);
        ez = _mm_blendv_ps(ez, ez2, cut);
    }
    out = _mm_or_ps(out, _mm_cmplt_ps(s2, _mm_set1_ps(v->minsize2)));
    if (v->ratio > 0.f) {
        const __m128 dx = _mm_sub_ps(x, _mm_set1_ps(v->cam[0])), dy = _mm_sub_ps(y, _mm_set1_ps(v->cam[1]));
        const __m128 dz = _mm_mul_ps(_mm_sub_ps(z, _mm_set1_ps(v->cam[2])), _mm_set1_ps(v->hscale));
        const __m128 d2 = _mm_add_ps(_mm_add_ps(_mm_mul_ps(dx, dx), _mm_mul_ps(dy, dy)), _mm_mul_ps(dz, dz));
        out = _mm_or_ps(out, _mm_cmpgt_ps(_mm_mul_ps(d2, _mm_set1_ps(v->ratio)), s2));
    }
    for (uint32_t p = 0; p < v->planes; p++) {
        if (_mm_movemask_ps(out) == 15) return 0;
        const __m128 nx = _mm_set1_ps(v->plane[p][0]), ny = _mm_set1_ps(v->plane[p][1]), nz = _mm_set1_ps(v->plane[p][2]);
        const __m128 d = _mm_set1_ps(v->plane[p][3]);
        const __m128 at = _mm_add_ps(_mm_add_ps(_mm_mul_ps(nx, x), _mm_mul_ps(ny, y)), _mm_mul_ps(nz, z));
        const __m128 reach = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_andnot_ps(sign, nx), ex), _mm_mul_ps(_mm_andnot_ps(sign, ny), ey)),
                                        _mm_mul_ps(_mm_andnot_ps(sign, nz), ez));
        /* a hair of room for the rounding of large coordinates */
        const __m128 slack = _mm_mul_ps(_mm_add_ps(_mm_andnot_ps(sign, at), _mm_andnot_ps(sign, d)), _mm_set1_ps(1e-6f));
        out = _mm_or_ps(out, _mm_cmplt_ps(_mm_add_ps(_mm_add_ps(at, reach), slack), d));
    }
    return ~_mm_movemask_ps(out) & 15;
}

/* one view of one list: what may be seen, into out. 0 = no memory (nothing was added) */
static int pw_cull(pw_list* L, const pw_view* v, pw_out* out, pw_counts* cnt)
{
    const uint32_t n0 = out->n;
    if (!L->visits) return 1;
    if (!pw_room((void**)&L->known, &L->known_cap, L->conds + 1u, 1) || !pw_out_room(out, out->n + L->items_left)) return 0;
    memset(L->known, 0, L->conds + 1u);
    cnt->tested += L->visits;
    for (uint32_t i = 0; i < L->visits; i += 4u) {      /* (the arrays have room to a multiple of 4) */
        int m = pw_test4(v, _mm_loadu_ps(L->vx + i), _mm_loadu_ps(L->vy + i), _mm_loadu_ps(L->vz + i),
                         _mm_loadu_ps(L->ex + i), _mm_loadu_ps(L->ey + i), _mm_loadu_ps(L->ez + i), _mm_loadu_ps(L->s2 + i));
        if (L->visits - i < 4u) m &= (1 << (L->visits - i)) - 1;
        while (m) {
            const uint32_t k = i + (uint32_t)__builtin_ctz((unsigned)m);
            m &= m - 1;
            const pw_cluster* c = &L->cl[L->vcl[k]];
            int in = 1;
            for (uint32_t q = 0; q < c->refs && in; q++) {
                const uint32_t ref = L->ref[c->ref0 + q], id = ref >> 1;
                if (!L->known[id]) L->known[id] = pw_cond_true(&L->cond[id], v) ? 1 : 2;
                in = (L->known[id] == 1) == (int)(ref & 1u);
            }
            if (!in) continue;
            cnt->passed++;
            const pw_item* it = L->item + c->item0;
            for (uint32_t q = 0; q < c->left; q++) {
                out->entry[out->n] = it[q].entry; out->inst[out->n] = it[q].inst; out->bucket[out->n] = it[q].bucket;
                out->n++;
            }
        }
    }
    cnt->items += out->n - n0;
    return 1;
}

/* ---- the flat lists (a cell's cross-fading props: job 208's input) --------------------------------------------------- *
 * A handful of entries a cell, 28 bytes each {id, instance, matrix address, item base, boxes address, level records'
 * address, their count, the boxes' size}. An entry's boxes each carry items for a range of detail levels; which level is
 * on is written every frame by the cross-fade (job 209), so the levels are read when a view is culled, never kept. */
typedef struct { uint32_t entry, inst; int8_t lo, hi; uint8_t bucket, always, owned, pad[3]; } pw_flat_item;
typedef struct { uint32_t item0; uint16_t items, left; uint32_t level; } pw_flat_box;       /* level: address of its level record */
/* mat: the object's own matrix, by which the game culls it; drawn: the one its draw instance points at (+0x1C), which may
 * be a blend of its last two places (pc_blend.h). Both are read anew every frame and only compared with what is here. */
typedef struct { uint8_t raw[28], mat[64], drawn[64]; uint8_t two; } pw_flat_entry;
typedef struct {
    pw_flat_entry* ent; uint32_t ents, ent_cap;
    pw_flat_box* box;   uint32_t boxes, box_cap;
    pw_flat_item* item; uint32_t items, item_cap;
    float* v;           uint32_t v_cap;                 /* 7 arrays: centre, half extent, size^2, v_cap / 7 each */
    uint32_t left;                                      /* the items the city does not draw */
    uint32_t mode;
} pw_flat;
static void pw_flat_free(pw_flat* F) { free(F->ent); free(F->box); free(F->item); free(F->v); memset(F, 0, sizeof *F); }

static void pw_flat_owners(pw_flat* F, pw_owns_fn owns, uint32_t pass)
{
    F->left = 0;
    for (uint32_t b = 0; b < F->boxes; b++) {
        pw_flat_box* x = &F->box[b]; x->left = 0;
        for (uint32_t i = 0; i < x->items; i++) { pw_flat_item* it = &F->item[x->item0 + i]; it->owned = owns && owns(it->entry, pass) ? 1 : 0; x->left = (uint16_t)(x->left + !it->owned); }
        F->left += x->left;
    }
}
static const uint8_t* pw_flat_drawn(const uint8_t* e, const uint8_t* mat, pw_read_fn read, void* user)      /* NULL = the same place */
{
    const uint8_t* p = read(user, pw_r32(e + 4) + 0x1Cu, 4);
    const uint8_t* d = p && pw_r32(p) ? read(user, pw_r32(p), 64) : NULL;
    if (!d || !memcmp(d, mat, 64)) return NULL;
    for (int i = 0; i < 16; i++) if ((i & 3) != 3 && !pw_sane(pw_rf(d + 4 * i))) return NULL;
    return d;
}
static void pw_flat_bounds(const pw_xform* X, const float c[3], const float h[3], float w[3], float q[3])
{
    pw_transform(X, c, w);
    for (int k = 0; k < 3; k++) q[k] = fabsf(h[0] * X->r[0][k]) + fabsf(h[1] * X->r[1][k]) + fabsf(h[2] * X->r[2][k]);
}
static void pw_xform_read(pw_xform* X, const uint8_t* m) { for (int r = 0; r < 4; r++) for (int k = 0; k < 3; k++) X->r[r][k] = pw_rf(m + 16 * r + 4 * k); }
/* is the list still what was read? n entries at list */
static int pw_flat_same(const pw_flat* F, const uint8_t* list, uint32_t n, pw_read_fn read, void* user)
{
    if (n != F->ents) return 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t* e = list + 28u * i;
        if (memcmp(e, F->ent[i].raw, 28)) return 0;
        const uint8_t* m = read(user, pw_r32(e + 8), 64);
        if (!m || memcmp(m, F->ent[i].mat, 64)) return 0;
        const uint8_t* d = pw_flat_drawn(e, m, read, user);
        if ((d != NULL) != F->ent[i].two || (d && memcmp(d, F->ent[i].drawn, 64))) return 0;
    }
    return 1;
}
static int pw_flat_read(pw_flat* F, const uint8_t* list, uint32_t n, uint32_t mode, pw_read_fn read, void* user, pw_owns_fn owns, uint32_t pass)
{
    F->ents = F->boxes = F->items = 0; F->left = 0; F->mode = mode;
    if (mode > 3u) return PW_BAD_OP;
    if (!pw_room((void**)&F->ent, &F->ent_cap, n, sizeof *F->ent)) return PW_NO_MEMORY;
    uint32_t total = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t* e = list + 28u * i;
        const uint32_t size = pw_r16(e + 26);
        const uint8_t* g = size >= 8u ? read(user, pw_r32(e + 16), size) : NULL;
        if (!g) return PW_BAD_READ;
        const uint32_t nb = pw_r32(g);
        if (nb > pw_r16(e + 24) || (uint64_t)8 + 28ull * nb > size) return PW_BAD_SIZE;
        total += nb;
    }
    if (!pw_room((void**)&F->box, &F->box_cap, total + 1u, sizeof *F->box) || !pw_room((void**)&F->v, &F->v_cap, 7u * ((total + 7u) & ~3u), sizeof(float))) return PW_NO_MEMORY;
    const uint32_t row = F->v_cap / 7u & ~3u;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t* e = list + 28u * i;
        const uint32_t size = pw_r16(e + 26);
        const uint8_t* g = read(user, pw_r32(e + 16), size), *m = read(user, pw_r32(e + 8), 64);
        if (!m) return PW_BAD_READ;
        memcpy(F->ent[i].raw, e, 28); memcpy(F->ent[i].mat, m, 64); F->ents = i + 1u;
        const uint8_t* d = pw_flat_drawn(e, m, read, user);
        F->ent[i].two = d != NULL;
        pw_xform X, D;
        pw_xform_read(&X, m);
        if (d) { memcpy(F->ent[i].drawn, d, 64); pw_xform_read(&D, d); }
        const uint32_t nb = pw_r32(g), all = pw_r32(g + 4), table = 8u + 28u * nb;
        for (uint32_t b = 0; b < nb; b++) {
            const uint8_t* bp = g + 8 + 28u * b;
            const uint32_t from = pw_r16(bp + 26), to = b + 1u < nb ? pw_r16(bp + 28 + 26) : all;
            pw_flat_box* x = &F->box[F->boxes];
            memset(x, 0, sizeof *x);
            x->item0 = F->items; x->level = pw_r32(e + 20) + 8u * b;
            if (to > from) {
                if (to - from > 4096u || (uint64_t)table + 16ull * to > size) return PW_BAD_SIZE;
                if (!pw_room((void**)&F->item, &F->item_cap, F->items + (to - from), sizeof *F->item)) return PW_NO_MEMORY;
                for (uint32_t k = from; k < to; k++) {
                    const uint8_t* ip = g + table + 16u * k;
                    if (ip[3 + mode] == 255) continue;
                    if (ip[3 + mode] >= PW_BUCKETS) return PW_BAD_BUCKET;
                    pw_flat_item* it = &F->item[F->items++];
                    memset(it, 0, sizeof *it);
                    it->entry = pw_r32(e + 12) + ((uint32_t)(int32_t)(int16_t)pw_r16(ip) << 4); it->inst = pw_r32(e + 4);
                    it->lo = (int8_t)((int32_t)((uint32_t)ip[2] << 28) >> 28); it->hi = (int8_t)((int32_t)((uint32_t)(ip[2] >> 4) << 28) >> 28);
                    it->bucket = ip[3 + mode]; it->always = ip[9] != 0;
                }
            }
            x->items = (uint16_t)(F->items - x->item0);
            float mn[3], mx[3], c[3], h[3], w[3], q[3]; int good = 1;
            for (int k = 0; k < 3; k++) { mn[k] = pw_rf(bp + 4 * k); mx[k] = pw_rf(bp + 12 + 4 * k); c[k] = (mn[k] + mx[k]) * 0.5f; h[k] = mx[k] - c[k]; }
            pw_flat_bounds(&X, c, h, w, q);
            if (d) {                                            /* round both places: it must not vanish at the view's edge */
                float w2[3], q2[3];
                pw_flat_bounds(&D, c, h, w2, q2);
                for (int k = 0; k < 3; k++) {
                    const float lo = fminf(w[k] - q[k], w2[k] - q2[k]), hi = fmaxf(w[k] + q[k], w2[k] + q2[k]);
                    w[k] = (lo + hi) * 0.5f; q[k] = (hi - lo) * 0.5f;
                }
            }
            for (int k = 0; k < 3; k++) if (!pw_sane(w[k]) || !pw_sane(q[k])) good = 0;
            for (int k = 0; k < 3; k++) { F->v[row * (uint32_t)k + F->boxes] = good ? w[k] : 0.f; if (!good) q[k] = PW_UNBOUNDED; F->v[row * (uint32_t)(3 + k) + F->boxes] = q[k]; }
            F->v[row * 6u + F->boxes] = 4.f * (q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
            F->boxes++;
        }
    }
    pw_flat_owners(F, owns, pass);
    return PW_OK;
}
/* job 208's rules for which items a box shows at its level */
static int pw_flat_shows(const pw_flat_item* it, uint32_t mode, const uint8_t lv[8])
{
    const int now = (int8_t)lv[2], was = (int8_t)lv[1];
    if (mode == 3u) return (it->hi <= 6 && it->lo > 5) || it->always;
    if (now <= it->lo && now >= it->hi) return 1;
    return mode != 2u && lv[0] == 1 && was <= it->lo && was >= it->hi;
}
static int pw_flat_cull(const pw_flat* F, const pw_view* v, pw_read_fn read, void* user, pw_out* out, pw_counts* cnt)
{
    if (!F->left) return 1;
    if (!pw_out_room(out, out->n + F->left)) return 0;
    const uint32_t row = F->v_cap / 7u & ~3u, n0 = out->n;
    cnt->tested += F->boxes;
    for (uint32_t i = 0; i < F->boxes; i += 4u) {
        const float* a = F->v + i;
        int m = pw_test4(v, _mm_loadu_ps(a), _mm_loadu_ps(a + row), _mm_loadu_ps(a + 2u * row), _mm_loadu_ps(a + 3u * row), _mm_loadu_ps(a + 4u * row),
                         _mm_loadu_ps(a + 5u * row), _mm_loadu_ps(a + 6u * row));
        if (F->boxes - i < 4u) m &= (1 << (F->boxes - i)) - 1;
        for (; m; m &= m - 1) {
            const pw_flat_box* x = &F->box[i + (uint32_t)__builtin_ctz((unsigned)m)];
            if (!x->left) continue;
            const uint8_t* p = read(user, x->level, 8);
            uint8_t lv[8] = { 0 };
            if (p) { const uint64_t w = __atomic_load_n((const uint64_t*)(const void*)p, __ATOMIC_RELAXED); memcpy(lv, &w, 8); }     /* (whole: the cross-fade writes it meanwhile) */
            cnt->passed++;
            for (uint32_t k = 0; k < x->items; k++) {
                const pw_flat_item* it = &F->item[x->item0 + k];
                if (it->owned || !pw_flat_shows(it, F->mode, lv)) continue;
                out->entry[out->n] = it->entry; out->inst[out->n] = it->inst; out->bucket[out->n] = it->bucket; out->n++;
            }
        }
    }
    cnt->items += out->n - n0;
    return 1;
}

/* ---- the batches the render list jobs read -------------------------------------------------------------------------- *
 * A batch: a 512-byte header {view, id, list address, byte 12, 248 bucket ends as u16 from +0x10} and its items, 8 bytes
 * each {entry, instance}, in bucket order. At most PW_BATCH_ITEMS in one (the job's buffers are made for that many). */
#define PW_BATCH_ITEMS 1792u
typedef struct { uint32_t view, id; uint8_t late; } pw_batch_key;
/* order[]: the items' numbers in bucket order (stable); ends[]: where each bucket ends */
static void pw_sort(const pw_out* o, uint32_t* order, uint32_t ends[PW_BUCKETS])
{
    uint32_t at[PW_BUCKETS] = { 0 }, sum = 0;
    for (uint32_t i = 0; i < o->n; i++) at[o->bucket[i]]++;
    for (uint32_t b = 0; b < PW_BUCKETS; b++) { const uint32_t c = at[b]; at[b] = sum; sum += c; ends[b] = sum; }
    for (uint32_t i = 0; i < o->n; i++) order[at[o->bucket[i]]++] = i;
}
/* batch [first, first + n) of the sorted items: its header (the list address goes in at +8 later) and its list */
static void pw_batch(const pw_out* o, const uint32_t* order, const uint32_t ends[PW_BUCKETS], uint32_t first, uint32_t n,
                     const pw_batch_key* k, uint8_t hdr[512], uint8_t* list)
{
    memset(hdr, 0, 512);
    const uint32_t w[2] = { __builtin_bswap32(k->view), __builtin_bswap32(k->id) };
    memcpy(hdr, w, 8);
    hdr[12] = k->late;
    for (uint32_t b = 0; b < PW_BUCKETS; b++) {
        const uint32_t e = ends[b] <= first ? 0 : ends[b] - first > n ? n : ends[b] - first;
        hdr[0x10 + 2 * b] = (uint8_t)(e >> 8); hdr[0x11 + 2 * b] = (uint8_t)e;
    }
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t q = order[first + i], t[2] = { __builtin_bswap32(o->entry[q]), __builtin_bswap32(o->inst[q]) };
        memcpy(list + 8u * i, t, 8);
    }
}

#endif
