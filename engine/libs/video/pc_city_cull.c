/* pc_city_cull.c -- culling and indirect draws for the city registry. What it does and what it needs: pc_city_cull.h.
 *
 * Three parts: the per-pass draw list and the view's numbers (host code, the unit test runs it), the CPU culler for a
 * GPU without the features (SSE4.1, four boxes at a time, then city_cull_one), and the Vulkan part (own entry points,
 * as vk_postfx.c has them; called by vk_city.inc on the thread that records).
 *
 * Every index and size here is bounded by what the arrays hold; a matrix, box or distance that is not finite makes an
 * object visible or skipped, never an out-of-range access. */
#if defined(PS3RECOMP_RSX_VULKAN)
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#endif
#include "pc_city_cull.h"
#include "pc_backing.h"
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  undef near
#  undef far
#else
#  include <sched.h>
#endif
#if defined(__x86_64__) || defined(_M_X64)
#include <smmintrin.h>
#define CITY_SSE 1
#endif

_Static_assert(sizeof(struct city_cull_params) == 16u * (4 + CITY_CULL_NPLANE + 2 + 3 + 4 + 4 + 1), "the shaders' V block");
_Static_assert(sizeof(struct city_cull_group) == 16 && sizeof(struct city_cull_slot) == 8, "the shaders' slot / grp");

int pc_city_cull_mode(void)
{
    static int m = -1;
    if (m < 0) {
        const char* e = getenv("PS3_PC_CITY_CULL");
        const int v = e && *e ? atoi(e) : 2;
        m = v < 0 ? 0 : v > 2 ? 2 : v;
    }
    return m;
}

/* ---- the pass's draw list -------------------------------------------------------------------------------------------- */
static int grow(void** p, uint32_t* cap, uint32_t need, size_t each)
{
    if (need <= *cap && *p) return 1;
    uint32_t n = *cap ? *cap : 1024u;
    while (n < need) n += n / 2u;
    void* q = realloc(*p, (size_t)n * each);
    if (!q) return 0;
    *p = q; *cap = n;
    return 1;
}

/* the draw group's per-object state as a small number: stencil (3 bits), offset (1 bit) */
static inline uint32_t state_index(uint32_t flags) { return ((flags >> 21) & 7u) << 1 | ((flags >> 18) & 1u); }
static inline uint32_t index_state(uint32_t s) { return (s >> 1) << 21 | (s & 1u) << 18; }

/* The key (bucket * 16 + state) of an instance in a pass at the view's generation, PC_CITY_NONE = not drawn in it: the life
 * pc_city_owns_at answers from. HIDDEN is not looked at: the shaders read it, so hiding an object does not move the list. */
static uint32_t slot_key(const struct pc_city_view* r, uint32_t pass, uint32_t id)
{
    const struct city_instance* i = &r->instances[id];
    if (!city_life_has(&r->life[id][pass], r->generation) || i->mesh >= r->mesh_count) return PC_CITY_NONE;
    const struct city_mesh* m = &r->meshes[i->mesh];
    if (m->material >= r->material_count) return PC_CITY_NONE;
    const uint32_t b = r->bucket_of[pass][m->material];
    /* (the polygon offset is the shadow maps' only: job 204 sets it in pass types 2 and 3, 0xB010, never in the picture's type 0;
     * the picture has the walls behind other parts there instead) */
    const uint32_t f = pass == CITY_PASS_SHADOW ? i->flags : (i->flags & ~CITY_INST_OFFSET) | (i->flags & CITY_INST_BACKING ? CITY_INST_OFFSET : 0u);
    return b < r->bucket_count[pass] ? b * 16u + state_index(f) : PC_CITY_NONE;
}

int city_cull_table_build(struct city_cull_table* t, const struct pc_city_view* r, uint32_t pass)
{
    if (pass >= CITY_PASS_COUNT) return -1;
    const uint32_t ni = r->instance_count, nk = r->bucket_count[pass] * 16u;
    if (!grow((void**)&t->key, &t->cap_inst, ni ? ni : 1u, 4) || !grow((void**)&t->map, &t->cap_map, nk ? nk : 1u, 4)) return -1;
    memset(t->map, 0, (size_t)nk * 4u);
    uint32_t ns = 0, ng = 0;
    for (uint32_t i = 0; i < ni; i++) {
        const uint32_t k = t->key[i] = slot_key(r, pass, i);
        if (k != PC_CITY_NONE) { if (!t->map[k]++) ng++; ns++; }
    }
    /* both arrays hold the new content behind the old one, to compare them: the GPU's copy stays when nothing moved */
    uint32_t cs = t->cap_slot, cg = t->cap_group;
    if (!grow((void**)&t->slot, &cs, (ns > t->nslot ? ns : t->nslot) * 2u + 2u, sizeof *t->slot)) return -1;
    t->cap_slot = cs;
    if (!grow((void**)&t->group, &cg, (ng > t->ngroup ? ng : t->ngroup) * 2u + 2u, sizeof *t->group)) return -1;
    t->cap_group = cg;
    struct city_cull_slot* const S = t->slot + t->nslot;
    struct city_cull_group* const G = t->group + t->ngroup;
    uint32_t at = 0, g = 0;
    for (uint32_t k = 0; k < nk; k++) {
        const uint32_t n = t->map[k];
        if (!n) continue;
        G[g] = (struct city_cull_group){ at, 0, k >> 4, index_state(k & 15u) };
        at += n; t->map[k] = g++;
    }
    for (uint32_t i = 0; i < ni; i++) {
        if (t->key[i] == PC_CITY_NONE) continue;
        const uint32_t gi = t->map[t->key[i]], mf = r->meshes[r->instances[i].mesh].flags;
        S[G[gi].first + G[gi].cap++] = (struct city_cull_slot){ i, gi };
        G[gi].state |= (mf & CITY_MESH_ALPHATEST ? CITY_GROUP_ALPHATEST : 0u) | (mf & CITY_MESH_TWOSIDED ? CITY_GROUP_TWOSIDED : 0u);
    }
    if (ns == t->nslot && ng == t->ngroup && !memcmp(S, t->slot, (size_t)ns * sizeof *S) && !memcmp(G, t->group, (size_t)ng * sizeof *G))
        return 0;
    memmove(t->slot, S, (size_t)ns * sizeof *S);
    memmove(t->group, G, (size_t)ng * sizeof *G);
    t->nslot = ns; t->ngroup = ng;
    if (++t->stamp == 0) t->stamp = 1;
    return 1;
}
int city_cull_table_copy(struct city_cull_table* o, const struct city_cull_table* t)
{
    if (!grow((void**)&o->slot, &o->cap_slot, t->nslot + 1u, sizeof *o->slot) || !grow((void**)&o->group, &o->cap_group, t->ngroup + 1u, sizeof *o->group)) return -1;
    if (t->nslot) memcpy(o->slot, t->slot, (size_t)t->nslot * sizeof *o->slot);
    if (t->ngroup) memcpy(o->group, t->group, (size_t)t->ngroup * sizeof *o->group);
    o->nslot = t->nslot; o->ngroup = t->ngroup; o->stamp = t->stamp;
    return 0;
}
void city_cull_table_free(struct city_cull_table* t)
{
    free(t->slot); free(t->group); free(t->key); free(t->map);
    memset(t, 0, sizeof *t);
}

/* ---- the same list from what moved -------------------------------------------------------------------------------------- */
#define NONE PC_CITY_NONE
static inline uint32_t group_key(const struct city_cull_group* g) { return g->bucket * 16u + state_index(g->state); }
static uint8_t slot_flags(const struct pc_city_view* r, uint32_t id)
{
    const uint32_t mf = r->meshes[r->instances[id].mesh].flags;
    return (uint8_t)((mf & CITY_MESH_ALPHATEST ? CITY_GROUP_ALPHATEST : 0u) | (mf & CITY_MESH_TWOSIDED ? CITY_GROUP_TWOSIDED : 0u));
}
static inline void key_count(struct city_cull_inc* q, uint32_t k, uint8_t f, uint32_t d)
{
    if (k == NONE) return;
    uint32_t* c = q->cnt + 3u * (size_t)k;
    c[0] += d; q->nslot += d;
    if (f & CITY_GROUP_ALPHATEST) c[1] += d;
    if (f & CITY_GROUP_TWOSIDED) c[2] += d;
}
int city_cull_inc_keys(struct city_cull_inc* q, const struct pc_city_view* r, uint32_t pass)
{
    if (pass >= CITY_PASS_COUNT) return -1;
    const uint32_t ni = r->instance_count, nk = r->bucket_count[pass] * 16u, k0 = q->cap_key, c0 = q->cap_cnt;
    const int some = q->ok && r->moved && r->moved_from == q->gen && ni >= q->ninst;
    int changed = !q->ok;
    q->ok = 0; q->nmv = 0;                              /* (until all of it is done) */
    if (!grow((void**)&q->key, &q->cap_key, ni + 1u, 4) || !grow((void**)&q->fl, &q->cap_fl, ni + 1u, 1) || !grow((void**)&q->cnt, &q->cap_cnt, 3u * nk + 3u, 4)) return -1;
    if (q->cap_key > k0) memset(q->key + k0, 0xFF, (size_t)(q->cap_key - k0) * 4u);
    if (q->cap_cnt > c0) memset(q->cnt + c0, 0, (size_t)(q->cap_cnt - c0) * 4u);
    if (nk > q->nkey) q->nkey = nk;                     /* (a bucket that went away: its counts are zero once its instances were looked at) */
    if (some) {
        if (!grow((void**)&q->mv, &q->cap_mv, r->nmoved + 1u, sizeof *q->mv)) return -1;
        for (uint32_t j = 0; j < r->nmoved; j++) {
            const uint32_t i = r->moved[j];
            if (i >= ni) continue;
            const uint32_t k = slot_key(r, pass, i), was = q->key[i];
            const uint8_t f = k == NONE ? 0 : slot_flags(r, i);
            if (k == was && (k == NONE || f == q->fl[i])) continue;
            key_count(q, was, q->fl[i], ~0u); key_count(q, k, f, 1u);
            q->key[i] = k; q->fl[i] = f; changed = 1;
            if (k != was) q->mv[q->nmv++] = (struct city_cull_move){ i, was, k };
        }
        q->all = 0; q->n_some++; q->n_moved += q->nmv;
    } else {
        memset(q->cnt, 0, (size_t)q->cap_cnt * 4u); q->nslot = 0;
        for (uint32_t i = 0; i < ni; i++) {
            const uint32_t k = slot_key(r, pass, i);
            const uint8_t f = k == NONE ? 0 : slot_flags(r, i);
            changed |= k != q->key[i] || (k != NONE && f != q->fl[i]);
            q->key[i] = k; q->fl[i] = f; key_count(q, k, f, 1u);
        }
        for (uint32_t i = ni; i < q->ninst; i++) { changed |= q->key[i] != NONE; q->key[i] = NONE; }
        q->all = 1; q->n_all++;
    }
    q->ninst = ni; q->gen = r->generation; q->ok = 1;
    return changed;
}
/* ascending; t: as much room again */
static void sort64(uint64_t* a, uint64_t* t, uint32_t n)
{
    if (n < 24u) { for (uint32_t i = 1; i < n; i++) { const uint64_t v = a[i]; uint32_t k = i; for (; k && a[k - 1u] > v; k--) a[k] = a[k - 1u]; a[k] = v; } return; }
    uint64_t diff = 0; uint64_t* const home = a;
    for (uint32_t i = 1; i < n; i++) diff |= a[i] ^ a[0];
    for (uint32_t sh = 0; sh < 64u; sh += 8u) {
        if (!(diff >> sh & 255u)) continue;
        uint32_t at[256] = { 0 };
        for (uint32_t i = 0; i < n; i++) at[a[i] >> sh & 255u]++;
        for (uint32_t v = 0, sum = 0; v < 256u; v++) { const uint32_t c = at[v]; at[v] = sum; sum += c; }
        for (uint32_t i = 0; i < n; i++) t[at[a[i] >> sh & 255u]++] = a[i];
        uint64_t* const s = a; a = t; t = s;
    }
    if (a != home) memcpy(home, a, (size_t)n * 8u);
}
int city_cull_inc_make(struct city_cull_inc* q, const struct city_cull_table* from, struct city_cull_table* to)
{
    if (!q->ok) return -1;
    q->ok = 0;
    uint32_t ng = 0;
    for (uint32_t k = 0; k < q->nkey; k++) ng += q->cnt[3u * (size_t)k] != 0;
    if (!grow((void**)&to->slot, &to->cap_slot, q->nslot + 1u, sizeof *to->slot) || !grow((void**)&to->group, &to->cap_group, ng + 1u, sizeof *to->group) ||
        !grow((void**)&to->map, &to->cap_map, q->nkey + 1u, 4)) return -1;
    struct city_cull_slot* const S = to->slot; struct city_cull_group* const G = to->group;
    uint32_t at = 0, g = 0;
    for (uint32_t k = 0; k < q->nkey; k++) {
        const uint32_t* c = q->cnt + 3u * (size_t)k;
        if (!c[0]) continue;
        G[g] = (struct city_cull_group){ at, c[0], k >> 4, index_state(k & 15u) | (c[1] ? CITY_GROUP_ALPHATEST : 0u) | (c[2] ? CITY_GROUP_TWOSIDED : 0u) };
        at += c[0]; to->map[k] = g++;
    }
    int whole = q->all || !from || !from->slot || q->nmv > q->nslot / 4u;
    if (!whole) {
        const uint32_t n = q->nmv;                      /* sort: those that go and those that come, by key and instance, and room to sort them */
        if (!grow((void**)&q->sort, &q->cap_sort, 4u * n + 4u, 8)) return -1;
        uint64_t *out = q->sort, *in = out + n + 1u, *tmp = in + n + 1u;
        uint32_t no = 0, nn = 0, o = 0, i = 0, og = 0;
        for (uint32_t k = 0; k < n; k++) {
            const struct city_cull_move* m = &q->mv[k];
            if (m->was != NONE) out[no++] = (uint64_t)m->was << 32 | m->id;
            if (m->now != NONE) in[nn++] = (uint64_t)m->now << 32 | m->id;
        }
        sort64(out, tmp, no); sort64(in, tmp, nn);
        out[no] = in[nn] = ~0ull;
        for (g = 0; g < ng && !whole; g++) {
            const uint32_t k = group_key(&G[g]);
            while (og < from->ngroup && group_key(&from->group[og]) < k) og++;
            while ((uint32_t)(out[o] >> 32) < k) o++;    /* (groups that went whole) */
            const int old = og < from->ngroup && group_key(&from->group[og]) == k;
            const struct city_cull_slot* a = old ? from->slot + from->group[og].first : NULL;
            const struct city_cull_slot* const e = old ? a + from->group[og].cap : NULL;
            struct city_cull_slot *d = S + G[g].first, *const de = d + G[g].cap;
            if (out[o] >> 32 != k && in[i] >> 32 != k) { /* nothing in this group */
                if ((uint32_t)(e - a) != G[g].cap) { whole = 1; break; }
                if (og == g) memcpy(d, a, (size_t)G[g].cap * sizeof *d);
                else for (uint32_t j = 0; j < G[g].cap; j++) { d[j].instance = a[j].instance; d[j].group = g; }
                continue;
            }
            for (;;) {
                const uint32_t x = in[i] >> 32 == k ? (uint32_t)in[i] : NONE, y = a < e ? a->instance : NONE;
                if (x == NONE && y == NONE) break;
                if (y <= x && out[o] == ((uint64_t)k << 32 | y)) { a++; o++; continue; }    /* it goes */
                if (d == de) { whole = 1; break; }
                d->group = g;
                if (y < x) { d++->instance = y; a++; } else { d++->instance = x; i++; }
            }
            if (d != de) whole = 1;
        }
        if (i != nn) whole = 1;
    }
    if (whole) {                                        /* all of them, by the keys alone */
        for (g = 0; g < ng; g++) G[g].cap = 0;
        for (uint32_t k = 0; k < q->ninst; k++) {
            if (q->key[k] == NONE) continue;
            const uint32_t gi = to->map[q->key[k]];
            S[G[gi].first + G[gi].cap++] = (struct city_cull_slot){ k, gi };
        }
    }
    to->nslot = q->nslot; to->ngroup = ng;
    if (++q->stamp == 0) q->stamp = 1;
    to->stamp = q->stamp; q->ok = 1;
    return 0;
}
void city_cull_inc_free(struct city_cull_inc* q)
{
    free(q->key); free(q->fl); free(q->cnt); free(q->mv); free(q->sort);
    memset(q, 0, sizeof *q);
}
#undef NONE

/* ---- the view's numbers ---------------------------------------------------------------------------------------------- */
static uint32_t pyr_levels(uint32_t tw, uint32_t th, uint32_t* w0, uint32_t* h0, uint32_t at[CITY_CULL_LEVELS], uint32_t* total)
{
    const uint32_t w = (tw + 3u) / 4u, h = (th + 3u) / 4u;
    uint32_t n = 0, off = 0;
    *w0 = w; *h0 = h;
    if (w && h)
        for (; n < CITY_CULL_LEVELS; ) {
            const uint32_t lw = (w + (1u << n) - 1u) >> n, lh = (h + (1u << n) - 1u) >> n;
            at[n++] = off; off += lw * lh;
            if (lw == 1u && lh == 1u) break;
        }
    *total = off;
    return n;
}
uint32_t city_cull_pyramid_floats(uint32_t tw, uint32_t th)
{
    uint32_t w, h, at[CITY_CULL_LEVELS], total;
    pyr_levels(tw, th, &w, &h, at, &total);
    return total;
}
static uint32_t band_words(uint32_t nslot) { return ((nslot + 63u) / 64u) * 2u; }
uint32_t city_cull_work_words(uint32_t nslot, uint32_t ngroup)
{
    const uint32_t t = band_words(nslot) * CITY_CULL_BANDS + 1u;
    return t * 2u + (t + 63u) / 64u + ngroup * CITY_CULL_BANDS;
}

void city_cull_params_make(struct city_cull_params* P, const struct city_cull_view* v, const float port[4],
                           uint32_t tw, uint32_t th, uint32_t samples, const struct pc_city_view* reg,
                           const struct city_cull_table* t, uint32_t slot_first, uint32_t group_first)
{
    memset(P, 0, sizeof *P);
    /* the vertex programs' epilogue: host.xyz = clip.xyz * xf[0..2] + clip.w * xf[4..6], host.w = clip.w */
    for (int i = 0; i < 4; i++) {
        const float* r = v->vp + 4 * i;
        for (int j = 0; j < 3; j++) P->row[j][i] = r[j] * v->xf[j] + r[3] * v->xf[4 + j];
        P->row[1][i] = -P->row[1][i];           /* that is the programs' clip space, y up: their translation turns it (setInvertY) */
        P->row[3][i] = r[3];
    }
    const float* const w = P->row[3];
    const int ortho = w[0] == 0.0f && w[1] == 0.0f && w[2] == 0.0f;
    uint32_t n = 0;
    for (int k = 0; k < 6; k++) {               /* left, right, top, bottom, near, far */
        if (k >= 4 && (v->flags & CITY_VIEW_NODEPTHCUT)) break;
        const float* r = P->row[k >> 1];
        const float sg = (k & 1) ? -1.0f : 1.0f, kw = k == 4 ? 0.0f : 1.0f;
        float q[4];
        for (int i = 0; i < 4; i++) q[i] = w[i] * kw + r[i] * sg;
        const float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
        if (!(l > 1e-20f) || !(l < 1e20f)) continue;        /* no such plane: nothing is cut by it */
        for (int i = 0; i < 4; i++) P->plane[n][i] = q[i] / l;
        n++;
    }
    for (uint32_t k = 0; k < v->nplane && k < CITY_VIEW_PLANES && n < CITY_CULL_NPLANE; k++, n++) {
        const float* q = v->plane[k];
        P->plane[n][0] = q[0]; P->plane[n][1] = q[1]; P->plane[n][2] = q[2];
        P->plane[n][3] = q[3] + (q[0] * v->cam[0] + q[1] * v->cam[1] + q[2] * v->cam[2]);
    }
    memcpy(P->cam, v->cam, 12); memcpy(P->eye, v->eye, 12);
    P->cam[3] = v->hscale > 0.0f ? v->hscale : 1.0f;
    P->eye[3] = v->fade_scale > 0.0f ? v->fade_scale : 1.0f;
    memcpy(P->port, port, 16);
    P->misc[0] = v->min_px > 0.0f ? v->min_px : 0.0f;
    P->misc[1] = samples > 1u ? 1.0f : 0.0f;    /* a resolved depth is one sample's: look one pixel further */
    P->misc[2] = samples > 1u ? 16.0f : 1.0f;   /* the standard sample positions lie on sixteenths */
    if (ortho) { P->band[0] = 0.25f; P->band[1] = 0.5f; P->band[2] = 0.75f; }          /* depth */
    else       { P->band[0] = 1500.0f; P->band[1] = 5000.0f; P->band[2] = 15000.0f; }  /* units from the camera */
    const uint32_t W = band_words(t->nslot), T = W * CITY_CULL_BANDS + 1u;
    P->a[0] = slot_first; P->a[1] = t->nslot; P->a[2] = group_first; P->a[3] = t->ngroup;
    P->b[0] = n; P->b[1] = ortho ? 1u : 0u; P->b[2] = reg->mesh_count; P->b[3] = reg->instance_count;
    P->c[0] = W; P->c[1] = T;
    uint32_t total, at[CITY_CULL_LEVELS] = { 0 };
    P->c[3] = pyr_levels(tw, th, &P->p[0], &P->p[1], at, &total);
    P->p[2] = tw; P->p[3] = th;
    memcpy(P->lvl, at, sizeof P->lvl);
    P->o[0] = T; P->o[1] = T * 2u; P->o[2] = T * 2u + (T + 63u) / 64u;
    /* the limits (false for a NaN): a class is too small when all of it is */
    P->band[3] = v->fade_zero > 0.0f ? v->fade_zero : 0.0f;
    if (v->min_size > 0.0f) {
        P->misc[3] = v->min_size < 1e18f ? v->min_size * v->min_size : 1e36f;
        while (P->o[3] + 1u < CITY_INST_SIZE_MASK && pc_city_size_bound(P->o[3] + 1u) <= v->min_size) P->o[3]++;
    }
}

/* ---- the CPU culler -------------------------------------------------------------------------------------------------- */
static inline float dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

/* pc_city_cull_glsl.h's test(), without the occlusion: keep them the same */
int city_cull_one(const struct city_cull_params* P, const struct city_mesh* m, const struct city_instance* I)
{
    if ((I->flags & CITY_INST_HIDDEN) || !m->index_count) return -1;
    float S[3], c[3], h[3], C[3], A[3][3];
    for (int r = 0; r < 3; r++) S[r] = dot3(I->world[r], m->sphere) + (I->world[r][3] - P->eye[r]);
    S[2] *= P->cam[3];
    const float d2 = dot3(S, S), fn = I->fade_near < P->band[3] ? 0.0f : I->fade_near * P->eye[3],
                ff = I->fade_far < P->band[3] ? 0.0f : I->fade_far * P->eye[3];
    if ((fn > 0.0f && d2 < fn * fn) || (ff < 1e18f && d2 >= ff * ff)) return -1;
    for (int k = 0; k < 3; k++) { c[k] = 0.5f * (m->box_min[k] + m->box_max[k]); h[k] = 0.5f * (m->box_max[k] - m->box_min[k]); }
    for (int r = 0; r < 3; r++) {
        C[r] = dot3(I->world[r], c) + (I->world[r][3] - P->cam[r]);
        for (int k = 0; k < 3; k++) A[k][r] = I->world[r][k] * h[k];
    }
    float e[3];
    for (int r = 0; r < 3; r++) e[r] = fabsf(A[0][r]) + fabsf(A[1][r]) + fabsf(A[2][r]);
    const uint32_t size = (I->flags >> CITY_INST_SIZE_SHIFT) & CITY_INST_SIZE_MASK;
    if (size ? size <= P->o[3] : 4.0f * dot3(e, e) < P->misc[3]) return -1;
    const float pad = 1e-6f * (fabsf(C[0]) + fabsf(C[1]) + fabsf(C[2]));
    for (uint32_t k = 0; k < P->b[0]; k++) {
        const float* n = P->plane[k];
        if (dot3(n, C) + n[3] + fabsf(dot3(n, A[0])) + fabsf(dot3(n, A[1])) + fabsf(dot3(n, A[2])) + pad < 0.0f) return -1;
    }
    float cc[4], a[3][4];
    for (int r = 0; r < 4; r++) {
        cc[r] = dot3(P->row[r], C) + P->row[r][3];
        for (int k = 0; k < 3; k++) a[k][r] = dot3(P->row[r], A[k]);
    }
    const float wmin = cc[3] - fabsf(a[0][3]) - fabsf(a[1][3]) - fabsf(a[2][3]);
    float key = wmin > 0.0f ? wmin : 0.0f;
    if (wmin > 1e-4f) {
        float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
        for (int k = 0; k < 8; k++) {
            float q[4];
            for (int r = 0; r < 4; r++) q[r] = cc[r] + (k & 1 ? a[0][r] : -a[0][r]) + (k & 2 ? a[1][r] : -a[1][r]) + (k & 4 ? a[2][r] : -a[2][r]);
            const float iw = q[3] > 1e-4f ? q[3] : 1e-4f;
            for (int r = 0; r < 3; r++) { const float s = q[r] / iw; if (s < mn[r]) mn[r] = s; if (s > mx[r]) mx[r] = s; }
        }
        if (P->b[1]) key = mn[2];
        float lo[2], hi[2], big = 0.0f;
        for (int r = 0; r < 2; r++) {
            lo[r] = P->port[r] + (mn[r] * 0.5f + 0.5f) * P->port[2 + r] - 0.01f;
            hi[r] = P->port[r] + (mx[r] * 0.5f + 0.5f) * P->port[2 + r] + 0.01f;
            const float g = P->misc[2], l0 = g > 1.0f ? lo[r] * g : lo[r] - 0.5f, l1 = g > 1.0f ? hi[r] * g : hi[r] - 0.5f;
            if (floorf(l1) < ceilf(l0)) return -1;
            if (hi[r] - lo[r] > big) big = hi[r] - lo[r];
        }
        if (big < P->misc[0]) return -1;
    }
    return key >= P->band[2] ? 3 : key >= P->band[1] ? 2 : key >= P->band[0] ? 1 : 0;
}

/* eleven floats per slot, four slots side by side: box centre and half size in world axes, the distance point, the range */
enum { SOA_CX, SOA_CY, SOA_CZ, SOA_EX, SOA_EY, SOA_EZ, SOA_SX, SOA_SY, SOA_SZ, SOA_NEAR, SOA_FAR, SOA_N };
int city_cull_soa_build(struct city_cull_soa* s, const struct city_cull_table* t, const struct pc_city_view* r)
{
    const uint32_t n4 = (t->nslot + 3u) / 4u;
    if (!grow((void**)&s->f, &s->cap, n4 * 4u * SOA_N + 1u, 4)) return -1;
    memset(s->f, 0, (size_t)n4 * 4u * SOA_N * 4u);
    for (uint32_t k = 0; k < t->nslot; k++) {
        const struct city_instance* I = &r->instances[t->slot[k].instance];
        const struct city_mesh* m = &r->meshes[I->mesh];
        float* f = s->f + (size_t)(k / 4u) * 4u * SOA_N + (k & 3u);
        for (int a = 0; a < 3; a++) {
            const float* w = I->world[a];
            float c = w[3], e = 0.0f;
            for (int j = 0; j < 3; j++) {
                c += w[j] * 0.5f * (m->box_min[j] + m->box_max[j]);
                e += fabsf(w[j]) * 0.5f * (m->box_max[j] - m->box_min[j]);
            }
            f[(SOA_CX + a) * 4] = c;
            f[(SOA_EX + a) * 4] = e + 2e-6f * (fabsf(c) + e);          /* outward: world coordinates round */
            f[(SOA_SX + a) * 4] = w[3] + dot3(w, m->sphere);
        }
        f[SOA_NEAR * 4] = I->fade_near; f[SOA_FAR * 4] = I->fade_far;
    }
    s->stamp = t->stamp;
    return 0;
}
void city_cull_soa_free(struct city_cull_soa* s) { free(s->f); memset(s, 0, sizeof *s); }

#if CITY_SSE
/* bit k set: slot k of the four may be drawn. Only ever drops what city_cull_one drops too: the world-axis box holds
 * the object's own, and the distance limits get a little room for the other order of additions. */
__attribute__((target("sse4.1")))
static unsigned quad_mask(const struct city_cull_params* P, const float* f)
{
#define L(i) _mm_loadu_ps(f + (i) * 4)
    const __m128 x = _mm_sub_ps(L(SOA_CX), _mm_set1_ps(P->cam[0])), y = _mm_sub_ps(L(SOA_CY), _mm_set1_ps(P->cam[1])),
                 z = _mm_sub_ps(L(SOA_CZ), _mm_set1_ps(P->cam[2]));
    const __m128 ex = L(SOA_EX), ey = L(SOA_EY), ez = L(SOA_EZ), sgn = _mm_set1_ps(-0.0f);
    __m128 out = _mm_setzero_ps();
    /* never stricter than city_cull_one: its margin (1e-6 of the distance to the camera) and the rounding of the world
     * positions kept in the arrays */
    const __m128 pad = _mm_add_ps(_mm_mul_ps(_mm_set1_ps(2e-6f), _mm_add_ps(_mm_add_ps(_mm_andnot_ps(sgn, x), _mm_andnot_ps(sgn, y)), _mm_andnot_ps(sgn, z))),
                                  _mm_set1_ps(1e-6f * (fabsf(P->cam[0]) + fabsf(P->cam[1]) + fabsf(P->cam[2]) + 1.0f)));
    for (uint32_t k = 0; k < P->b[0]; k++) {
        const __m128 a = _mm_set1_ps(P->plane[k][0]), b = _mm_set1_ps(P->plane[k][1]), c = _mm_set1_ps(P->plane[k][2]);
        const __m128 d = _mm_add_ps(_mm_add_ps(_mm_mul_ps(a, x), _mm_mul_ps(b, y)), _mm_add_ps(_mm_mul_ps(c, z), _mm_set1_ps(P->plane[k][3])));
        const __m128 e = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_andnot_ps(sgn, a), ex), _mm_mul_ps(_mm_andnot_ps(sgn, b), ey)),
                                    _mm_mul_ps(_mm_andnot_ps(sgn, c), ez));
        out = _mm_or_ps(out, _mm_cmplt_ps(_mm_add_ps(_mm_add_ps(d, e), pad), _mm_setzero_ps()));
        if (_mm_movemask_ps(out) == 15) return 0;
    }
    const __m128 sx = _mm_sub_ps(L(SOA_SX), _mm_set1_ps(P->eye[0])), sy = _mm_sub_ps(L(SOA_SY), _mm_set1_ps(P->eye[1])),
                 sz = _mm_mul_ps(_mm_sub_ps(L(SOA_SZ), _mm_set1_ps(P->eye[2])), _mm_set1_ps(P->cam[3]));
    const __m128 dist = _mm_sqrt_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(sx, sx), _mm_mul_ps(sy, sy)), _mm_mul_ps(sz, sz)));
    const float big = fabsf(P->eye[0]) + fabsf(P->eye[1]) + fabsf(P->eye[2]) + 1.0f;
    const __m128 room = _mm_mul_ps(_mm_set1_ps(4e-6f), _mm_add_ps(dist, _mm_set1_ps(big)));
    const __m128 fs = _mm_set1_ps(P->eye[3]), zero = _mm_set1_ps(P->band[3]);       /* below fade_zero: 0 */
    const __m128 fn = _mm_andnot_ps(_mm_cmplt_ps(L(SOA_NEAR), zero), _mm_mul_ps(L(SOA_NEAR), fs)),
                 ff = _mm_andnot_ps(_mm_cmplt_ps(L(SOA_FAR), zero), _mm_mul_ps(L(SOA_FAR), fs));
    out = _mm_or_ps(out, _mm_cmplt_ps(_mm_add_ps(dist, room), fn));
    out = _mm_or_ps(out, _mm_and_ps(_mm_cmplt_ps(ff, _mm_set1_ps(1e18f)), _mm_cmpgt_ps(_mm_sub_ps(dist, room), ff)));
    return (unsigned)_mm_movemask_ps(out) ^ 15u;
#undef L
}
#endif

uint32_t city_cull_cpu(const struct city_cull_params* P, const struct city_cull_table* t, const struct city_cull_soa* s,
                       const struct pc_city_view* reg, uint32_t* cmd, uint32_t* vis, uint32_t* count)
{
    uint32_t total = 0;
    for (uint32_t g = 0; g < t->ngroup; g++) {
        const struct city_cull_group* G = &t->group[g];
        uint32_t n[CITY_CULL_BANDS] = { 0 }, m = 0;
        const uint32_t end = G->first + G->cap;
        /* the survivors with their band in front of the id (an id has 30 bits), then sorted by band into cmd's own
         * firstInstance words: the group's range of cmd is free until the sort is done */
        for (uint32_t k = G->first; k < end; ) {
            const uint32_t q = k & ~3u;
            const uint32_t stop = q + 4u < end ? q + 4u : end;
#if CITY_SSE
            const unsigned mask = quad_mask(P, s->f + (size_t)(q / 4u) * 4u * SOA_N);
#else
            const unsigned mask = 15u; (void)s;
#endif
            for (; k < stop; k++) {
                if (!((mask >> (k & 3u)) & 1u)) continue;
                const uint32_t id = t->slot[k].instance;
                const struct city_instance* I = &reg->instances[id];
                const int b = I->mesh < reg->mesh_count ? city_cull_one(P, &reg->meshes[I->mesh], I) : -1;
                if (b < 0) continue;
                cmd[(G->first + m++) * 5u + 4u] = id | (uint32_t)b << 30;
                n[b]++;
            }
        }
        uint32_t at[CITY_CULL_BANDS], a = G->first;
        for (uint32_t b = 0; b < CITY_CULL_BANDS; b++) { at[b] = a; a += n[b]; }
        for (uint32_t k = 0; k < m; k++) { const uint32_t w = cmd[(G->first + k) * 5u + 4u]; vis[at[w >> 30]++] = w & 0x3FFFFFFFu; }
        for (uint32_t k = G->first; k < G->first + m; k++) {
            const struct city_mesh* M = &reg->meshes[reg->instances[vis[k]].mesh];
            uint32_t* c = cmd + (size_t)k * 5u;
            c[0] = M->index_count; c[1] = 1u; c[2] = M->first_index; c[3] = (uint32_t)M->vertex_offset; c[4] = k;
        }
        count[g] = m; count[t->ngroup + g] = n[0] + n[1];
        total += m;
    }
    return total;
}

#include "pc_city_cull_gen.inc"      /* which draw list a mark draws: generations, trial, withdrawal */

static struct city_cull_view s_now;
const struct city_cull_view* pc_city_cull_view_now(void) { return &s_now; }

/* ==== the Vulkan part ================================================================================================= */
#if defined(PS3RECOMP_RSX_VULKAN)
#include "pc_city_cull_glsl.h"
#include "rsx_shader_spirv.h"

#define CLOG(...) fprintf(stderr, "[city-cull] " __VA_ARGS__)
#define CC_FNS(X) \
    X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkCreateSampler) X(vkDestroySampler) \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateComputePipelines) X(vkDestroyPipeline) \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) \
    X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdDispatch) X(vkCmdPipelineBarrier) \
    X(vkCmdCopyBuffer) X(vkCmdFillBuffer) X(vkCmdDrawIndexed) X(vkCmdDrawIndexedIndirect) \
    X(vkCmdSetStencilReference) X(vkCmdSetDepthBias)
#define X(n) static PFN_##n q##n;
CC_FNS(X)
#undef X
static PFN_vkCmdDrawIndexedIndirectCountKHR qdiic;

#define CC_SLOTS 4u         /* frame-in-flight slots taken (the backend has 2) */
#define CC_SETS  6u         /* descriptor sets a slot may use up in one frame (a buffer that grew takes a new one) */
#define CC_ZSETS 4u         /* depth targets tested against in one frame */
#define CC_DEAD  64u
enum { PL_CULL, PL_SUM, PL_BLOCKS, PL_GROUPS, PL_EMIT, PL_PYR0, PL_PYRN, PL_N };

#define CC_RB  (512u << 10)  /* words of a counted frame's results, of at most CC_RBR culls and CC_RBG groups */
#define CC_RBR 32u
#define CC_RBG 16384u
#ifndef CC_LINE_S           /* (test_pc_city_vk takes shorter ones) */
#define CC_COUNT_S 2        /* seconds from one counted frame to the next */
#define CC_LINE_S  30       /* from one line in the log to the next */
#endif
typedef struct { VkBuffer buf; VkDeviceMemory mem; uint8_t* ptr; VkDeviceSize size; } cc_buf;
static struct {
    int ready, gpu;
    struct pc_city_cull_vk_dev d;
    VkPhysicalDeviceMemoryProperties mp;
    VkDeviceSize ub_align, sb_align; uint32_t max_draws;
    VkDescriptorSetLayout dsl, zdsl; VkPipelineLayout pl; VkDescriptorPool pool; VkSampler samp;
    VkPipeline pipe[PL_N];
    /* device-local: the draw lists, scratch, the output (commands, ids, counts), last frame's visible set, the pyramid */
    cc_buf slots, groups, work, out, seen, pyr;
    uint32_t cap_slot, cap_group;           /* one pass's list: out and work hold one, slots and groups each pass's */
    uint32_t gen;                           /* a buffer above was replaced: the sets must be written again */
    int seen_new;
    struct {
        cc_buf host; VkDeviceSize at;       /* the frame's uniforms and copies, and the CPU culler's draws */
        uint32_t serial, used;
        VkDescriptorSet set[CC_SETS]; uint32_t set_gen, set_reg, set_at, nset;
        VkDescriptorSet zset[CC_ZSETS]; VkImageView zview[CC_ZSETS]; uint32_t nz;
    } s[CC_SLOTS];
    struct { cc_buf b; uint32_t serial; } dead[CC_DEAD];
    const struct city_cull_table* cur;      /* the list of the mark being drawn (pc_city_cull_begin) */
    uint32_t up_stamp[CITY_PASS_COUNT];     /* the list each pass's half of slots / groups holds */
    /* the last cull, for the draws */
    struct { const struct city_cull_table* t; VkBuffer buf; VkDeviceSize cmd, vis, cnt, vis_bytes; const uint32_t *n, *c; } last;   /* n, c: the CPU culler's counts and commands */
    uint32_t* cpu; size_t cpu_cap;          /* the CPU culler's output, before it is copied to the GPU */
    const struct pc_city_depth_ops* zops;
    uint64_t n_views, n_rounds, n_calls, n_binds, n_left, n_upload, n_oom;
    /* the counted frame (struct pc_city_counted): each cull's counts and commands, copied out */
    cc_buf rb;
    struct {
        int on; uint32_t serial, used, usedg, n; time_t at;
        struct { uint32_t first, cmd, g0, n, pass; } r[CC_RBR];
        uint32_t gfirst[CC_RBG];
    } sm;
    struct cc_sum { uint64_t old[2], calls, views, drawn[CITY_PASS_COUNT], tris[CITY_PASS_COUNT], tris_drawn[CITY_PASS_COUNT]; uint32_t frames, samples, missed; } win;
    uint32_t objects[CITY_PASS_COUNT]; time_t win_at;
    struct { uint64_t old[2]; uint32_t frames; } alone;     /* frames without any city in them, in a row */
    uint64_t was_calls, was_views;
    struct pc_city_counted counted;
    uint32_t sync_serial; int synced;
} C;

static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < C.mp.memoryTypeCount; i++)
        if ((bits >> i & 1u) && (C.mp.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}
static void buf_free(cc_buf* b)
{
    if (b->buf) qvkDestroyBuffer(C.d.dev, b->buf, NULL);
    if (b->mem) qvkFreeMemory(C.d.dev, b->mem, NULL);
    memset(b, 0, sizeof *b);
}
static int buf_make(cc_buf* b, VkDeviceSize size, VkBufferUsageFlags use, int host)
{
    memset(b, 0, sizeof *b);
    VkBufferCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = use };
    if (qvkCreateBuffer(C.d.dev, &ci, NULL, &b->buf) != VK_SUCCESS) return -1;
    VkMemoryRequirements r;
    qvkGetBufferMemoryRequirements(C.d.dev, b->buf, &r);
    uint32_t mt = mem_type(r.memoryTypeBits, host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                                  : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (host == 2) {                                    /* read by the CPU: cached, where there is such memory */
        const uint32_t c = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        if (c != UINT32_MAX) mt = c;
    }
    if (mt == UINT32_MAX && !host) mt = mem_type(r.memoryTypeBits, 0);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mt };
    if (mt == UINT32_MAX || qvkAllocateMemory(C.d.dev, &ai, NULL, &b->mem) != VK_SUCCESS ||
        qvkBindBufferMemory(C.d.dev, b->buf, b->mem, 0) != VK_SUCCESS ||
        (host && qvkMapMemory(C.d.dev, b->mem, 0, VK_WHOLE_SIZE, 0, (void**)&b->ptr) != VK_SUCCESS)) { buf_free(b); return -1; }
    b->size = size;
    return 0;
}
/* a buffer the GPU may still read: freed once the frames that saw it are done */
static void buf_retire(cc_buf* b, uint32_t serial)
{
    if (!b->buf) return;
    for (uint32_t i = 0; i < CC_DEAD; i++)
        if (!C.dead[i].b.buf) { C.dead[i].b = *b; C.dead[i].serial = serial; memset(b, 0, sizeof *b); return; }
    CLOG("the list of retired buffers is full: %llu bytes stay allocated until the end\n", (unsigned long long)b->size);
    memset(b, 0, sizeof *b);
}
static int buf_need(cc_buf* b, VkDeviceSize size, VkBufferUsageFlags use, uint32_t serial)
{
    if (b->buf && b->size >= size) return 0;
    cc_buf n;
    if (buf_make(&n, size, use, 0)) { C.n_oom++; return -1; }
    buf_retire(b, serial);
    *b = n; C.gen++;
    return 1;
}

#define SB (VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT)
static VkDeviceSize up(VkDeviceSize v, VkDeviceSize a) { return (v + a - 1u) / a * a; }
static VkDeviceSize out_vis(void) { return up((VkDeviceSize)C.cap_slot * 20u, 256u); }
static VkDeviceSize out_cnt(void) { return up(out_vis() + (VkDeviceSize)C.cap_slot * 4u, 256u); }
/* room for ns slots and ng groups in a pass; grows by halves so a growing city does not come back every frame */
static int room_for(uint32_t ns, uint32_t ng, uint32_t ninst, uint32_t serial)
{
    if (ns > C.cap_slot || ng > C.cap_group || !C.out.buf) {
        uint32_t cs = C.cap_slot ? C.cap_slot : 32768u, cg = C.cap_group ? C.cap_group : 1024u;
        while (cs < ns) cs += cs / 2u;
        while (cg < ng) cg += cg / 2u;
        const uint32_t os = C.cap_slot, og = C.cap_group;
        C.cap_slot = cs; C.cap_group = cg;
        memset(C.up_stamp, 0, sizeof C.up_stamp);       /* new buffers: both lists again; also when a later one of these fails */
        if (buf_need(&C.slots, (VkDeviceSize)cs * 8u * CITY_PASS_COUNT, SB, serial) < 0 || buf_need(&C.groups, (VkDeviceSize)cg * 16u * CITY_PASS_COUNT, SB, serial) < 0 ||
            buf_need(&C.work, (VkDeviceSize)city_cull_work_words(cs, cg) * 4u, SB, serial) < 0 ||
            buf_need(&C.out, out_cnt() + (VkDeviceSize)cg * 8u, SB | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, serial) < 0) {
            C.cap_slot = os; C.cap_group = og;
            return -1;
        }
    }
    uint32_t ci = (uint32_t)(C.seen.size / 4u);
    if (ninst > ci) {
        if (!ci) ci = 32768u;
        while (ci < ninst) ci += ci / 2u;
        if (buf_need(&C.seen, (VkDeviceSize)ci * 4u, SB, serial) < 0) return -1;
        C.seen_new = 1;
    }
    return 0;
}

/* the frame's host memory */
static uint8_t* host_take(uint32_t slot, uint32_t serial, VkDeviceSize n, VkDeviceSize align, VkBuffer* buf, VkDeviceSize* off)
{
    cc_buf* b = &C.s[slot].host;
    VkDeviceSize at = up(C.s[slot].at, align);
    if (!b->buf || at + n > b->size) {
        VkDeviceSize z = b->size ? b->size : 1u << 20;
        while (z < n + align) z *= 2u;
        if (b->buf) z = z > b->size ? z : b->size * 2u;
        cc_buf nb;
        if (buf_make(&nb, z, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, 1)) { C.n_oom++; return NULL; }
        buf_retire(b, serial);
        *b = nb; at = 0; C.gen++;
    }
    C.s[slot].at = at + n;
    *buf = b->buf; *off = at;
    return b->ptr + at;
}

static void bar(VkCommandBuffer c, VkPipelineStageFlags ss, VkAccessFlags sa, VkPipelineStageFlags ds, VkAccessFlags da)
{
    VkMemoryBarrier m = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = sa, .dstAccessMask = da };
    qvkCmdPipelineBarrier(c, ss, ds, 0, 1, &m, 0, NULL, 0, NULL);
}
#define ST_CS VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
#define ST_TR VK_PIPELINE_STAGE_TRANSFER_BIT
#define ST_DRAW (VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT)
#define AC_RW (VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT)

int  pc_city_cull_vk_ready(void) { return C.ready; }
void pc_city_cull_depth_ops(const struct pc_city_depth_ops* ops) { C.zops = ops; }
static int zfirst_on(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("PS3_PC_CITY_ZFIRST"); on = !(e && *e == '0'); }
    return on && C.zops && C.zops->bind;
}

static VkPipeline pipe_make(const char* glsl, const char* name)
{
    static uint32_t words[32768];
    static char log[4096];
    uint32_t n = 0;
    log[0] = 0;
    if (rsx_glsl_to_spirv(glsl, RSX_SHADER_STAGE_COMPUTE, words, sizeof words / 4u, &n, log, sizeof log) != 0 || !n) {
        CLOG("shader %s: %s\n", name, log);
        return VK_NULL_HANDLE;
    }
    VkShaderModuleCreateInfo mi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = (size_t)n * 4u, .pCode = words };
    VkShaderModule m = VK_NULL_HANDLE;
    if (qvkCreateShaderModule(C.d.dev, &mi, NULL, &m) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main" },
        .layout = C.pl };
    VkPipeline p = VK_NULL_HANDLE;
    if (qvkCreateComputePipelines(C.d.dev, C.d.cache, 1, &ci, NULL, &p) != VK_SUCCESS) p = VK_NULL_HANDLE;
    qvkDestroyShaderModule(C.d.dev, m, NULL);
    if (!p) CLOG("shader %s: no pipeline\n", name);
    return p;
}

static int gpu_init(const VkPhysicalDeviceLimits* lim)
{
    if (!C.d.multi_draw) { CLOG("no multiDrawIndirect / drawIndirectFirstInstance\n"); return -1; }
    if (lim->maxPerStageDescriptorStorageBuffers < 10u || lim->maxComputeWorkGroupInvocations < 64u || lim->maxComputeSharedMemorySize < 256u) {
        CLOG("compute limits too small (%u storage buffers)\n", lim->maxPerStageDescriptorStorageBuffers);
        return -1;
    }
    VkDescriptorSetLayoutBinding b[11];
    for (uint32_t i = 0; i < 11u; i++)
        b[i] = (VkDescriptorSetLayoutBinding){ i, i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 11, .pBindings = b };
    if (qvkCreateDescriptorSetLayout(C.d.dev, &li, NULL, &C.dsl) != VK_SUCCESS) return -1;
    VkDescriptorSetLayoutBinding zb = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    li.bindingCount = 1; li.pBindings = &zb;
    if (qvkCreateDescriptorSetLayout(C.d.dev, &li, NULL, &C.zdsl) != VK_SUCCESS) return -1;
    const VkDescriptorSetLayout ls[2] = { C.dsl, C.zdsl };
    VkPushConstantRange pr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 8 };
    VkPipelineLayoutCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 2, .pSetLayouts = ls,
                                      .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
    if (qvkCreatePipelineLayout(C.d.dev, &pi, NULL, &C.pl) != VK_SUCCESS) return -1;
    VkDescriptorPoolSize ps[3] = { { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, CC_SLOTS * CC_SETS }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, CC_SLOTS * CC_SETS * 10u },
                                   { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, CC_SLOTS * CC_ZSETS } };
    VkDescriptorPoolCreateInfo di = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = CC_SLOTS * (CC_SETS + CC_ZSETS),
                                      .poolSizeCount = 3, .pPoolSizes = ps };
    if (qvkCreateDescriptorPool(C.d.dev, &di, NULL, &C.pool) != VK_SUCCESS) return -1;
    for (uint32_t s = 0; s < CC_SLOTS; s++) {
        VkDescriptorSetLayout l[CC_SETS + CC_ZSETS];
        VkDescriptorSet o[CC_SETS + CC_ZSETS];
        for (uint32_t i = 0; i < CC_SETS + CC_ZSETS; i++) l[i] = i < CC_SETS ? C.dsl : C.zdsl;
        VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = C.pool,
                                           .descriptorSetCount = CC_SETS + CC_ZSETS, .pSetLayouts = l };
        if (qvkAllocateDescriptorSets(C.d.dev, &ai, o) != VK_SUCCESS) return -1;
        memcpy(C.s[s].set, o, sizeof C.s[s].set); memcpy(C.s[s].zset, o + CC_SETS, sizeof C.s[s].zset);
    }
    VkSamplerCreateInfo si = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE };
    if (qvkCreateSampler(C.d.dev, &si, NULL, &C.samp) != VK_SUCCESS) return -1;
    static const struct { const char *src, *name; } sh[PL_N] = { { CITY_CULL_GLSL, "cull" }, { CITY_SUM_GLSL, "sum" }, { CITY_BLOCKS_GLSL, "blocks" },
        { CITY_GROUPS_GLSL, "groups" }, { CITY_EMIT_GLSL, "emit" }, { CITY_PYR0_GLSL, "pyramid 0" }, { CITY_PYRN_GLSL, "pyramid n" } };
    for (int i = 0; i < PL_N; i++) if (!(C.pipe[i] = pipe_make(sh[i].src, sh[i].name))) return -1;
    if (room_for(1, 1, 1, 0)) return -1;
    if (buf_make(&C.rb, CC_RB * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 2)) memset(&C.rb, 0, sizeof C.rb);    /* only the log's numbers */
    /* the pyramid of a 1080p target now; a larger target's at its first use (one allocation, then kept) */
    return buf_need(&C.pyr, (VkDeviceSize)city_cull_pyramid_floats(1920, 1080) * 4u, SB, 0) < 0 ? -1 : 0;
}

int pc_city_cull_vk_init(const struct pc_city_cull_vk_dev* d)
{
    if (C.ready) return 0;
    free(C.cpu);
    memset(&C, 0, sizeof C);
    if (!pc_city_on() || !pc_city_cull_mode()) { CLOG("off (PS3_PC_CITY / PS3_PC_CITY_CULL)\n"); return -1; }
    C.d = *d;
#define X(n) if (!(q##n = (PFN_##n)d->gdpa(d->dev, #n))) { CLOG("no " #n "\n"); return -1; }
    CC_FNS(X)
#undef X
    qdiic = d->draw_count ? (PFN_vkCmdDrawIndexedIndirectCountKHR)d->gdpa(d->dev, "vkCmdDrawIndexedIndirectCountKHR") : NULL;
    PFN_vkGetPhysicalDeviceMemoryProperties gm = (PFN_vkGetPhysicalDeviceMemoryProperties)d->gipa(d->inst, "vkGetPhysicalDeviceMemoryProperties");
    PFN_vkGetPhysicalDeviceProperties gp = (PFN_vkGetPhysicalDeviceProperties)d->gipa(d->inst, "vkGetPhysicalDeviceProperties");
    if (!gm || !gp) return -1;
    VkPhysicalDeviceProperties pr;
    gm(d->phys, &C.mp); gp(d->phys, &pr);
    C.ub_align = pr.limits.minUniformBufferOffsetAlignment > 16u ? pr.limits.minUniformBufferOffsetAlignment : 16u;
    C.sb_align = pr.limits.minStorageBufferOffsetAlignment > 16u ? pr.limits.minStorageBufferOffsetAlignment : 16u;
    C.max_draws = d->multi_draw ? pr.limits.maxDrawIndirectCount : 1u;
    if (!C.max_draws) C.max_draws = 1u;
    C.ready = 1;
    C.gpu = pc_city_cull_mode() == 2 && gpu_init(&pr.limits) == 0;
    city_cull_gen_start(!C.gpu);
    CLOG("on: %s culls, %s (PS3_PC_CITY_CULL)\n", C.gpu ? "the GPU" : "the CPU",
         C.gpu ? (qdiic ? "indirect draws with a count from the GPU" : "indirect draws, unused ones empty (no VK_KHR_draw_indirect_count)")
               : (d->multi_draw ? "indirect draws" : "one draw call per object"));
    return 0;
}

void pc_city_cull_vk_shutdown(void)
{
    if (!C.d.dev || !qvkDestroyBuffer) return;
    if (C.ready) city_cull_gen_stop();
    for (uint32_t i = 0; i < CC_DEAD; i++) buf_free(&C.dead[i].b);
    for (uint32_t i = 0; i < CC_SLOTS; i++) buf_free(&C.s[i].host);
    buf_free(&C.slots); buf_free(&C.groups); buf_free(&C.work); buf_free(&C.out); buf_free(&C.seen); buf_free(&C.pyr); buf_free(&C.rb);
    for (int i = 0; i < PL_N; i++) if (C.pipe[i]) qvkDestroyPipeline(C.d.dev, C.pipe[i], NULL);
    if (C.samp) qvkDestroySampler(C.d.dev, C.samp, NULL);
    if (C.pool) qvkDestroyDescriptorPool(C.d.dev, C.pool, NULL);
    if (C.pl) qvkDestroyPipelineLayout(C.d.dev, C.pl, NULL);
    if (C.dsl) qvkDestroyDescriptorSetLayout(C.d.dev, C.dsl, NULL);
    if (C.zdsl) qvkDestroyDescriptorSetLayout(C.d.dev, C.zdsl, NULL);
    free(C.cpu);
    memset(&C, 0, sizeof C);
}

/* the frame's first use of its slot: the GPU is done with everything the slot held */
static void slot_begin(uint32_t slot, uint32_t serial)
{
    if (C.s[slot].used && C.s[slot].serial == serial) return;
    C.s[slot].used = 1; C.s[slot].serial = serial;
    C.s[slot].at = 0; C.s[slot].nset = 0; C.s[slot].nz = 0; C.s[slot].set_gen = 0;
    for (uint32_t i = 0; i < CC_DEAD; i++)
        if (C.dead[i].b.buf && serial - C.dead[i].serial > CC_SLOTS) buf_free(&C.dead[i].b);
}

/* the mark's draw list on the GPU: each pass has its half of the two buffers, copied again only when another list than
 * the last one is drawn. -1 = no memory */
static int list_upload(const struct pc_city_cull_rec* r, const struct pc_city_view* reg, uint32_t pass, const struct city_cull_table* t)
{
    if (room_for(t->nslot, t->ngroup, reg->instance_count, r->serial)) return -1;
    if (!t->nslot || C.up_stamp[pass] == t->stamp) return 0;
    VkBuffer hb; VkDeviceSize ho;
    const VkDeviceSize sb = (VkDeviceSize)t->nslot * 8u, gb = (VkDeviceSize)t->ngroup * 16u;
    uint8_t* h = host_take(r->slot, r->serial, up(sb, 16u) + gb, 16u, &hb, &ho);
    if (!h) return -1;
    memcpy(h, t->slot, (size_t)sb); memcpy(h + up(sb, 16u), t->group, (size_t)gb);
    const VkBufferCopy a = { ho, (VkDeviceSize)pass * C.cap_slot * 8u, sb }, b = { ho + up(sb, 16u), (VkDeviceSize)pass * C.cap_group * 16u, gb };
    qvkCmdCopyBuffer(r->cmd, hb, C.slots.buf, 1, &a);
    qvkCmdCopyBuffer(r->cmd, hb, C.groups.buf, 1, &b);
    bar(r->cmd, ST_TR, VK_ACCESS_TRANSFER_WRITE_BIT, ST_CS, VK_ACCESS_SHADER_READ_BIT);
    C.up_stamp[pass] = t->stamp;
    C.n_upload++;
    return 0;
}

static VkDescriptorSet the_set(const struct pc_city_cull_rec* r, const struct pc_city_view* reg, const struct pc_city_vk_buffers* vb)
{
    /* a set of this frame is never written again while the frame records: a changed buffer takes the next one */
    if (C.s[r->slot].nset && C.s[r->slot].set_gen == C.gen && C.s[r->slot].set_reg == reg->buffers_generation) return C.s[r->slot].set[C.s[r->slot].set_at];
    if (C.s[r->slot].nset >= CC_SETS) return VK_NULL_HANDLE;
    const uint32_t k = C.s[r->slot].nset++;
    const VkDescriptorSet set = C.s[r->slot].set[k];
    VkDescriptorBufferInfo bi[11] = {
        { C.s[r->slot].host.buf, 0, sizeof(struct city_cull_params) }, { vb->mesh, 0, vb->mesh_bytes }, { vb->instance, 0, vb->instance_bytes },
        { C.slots.buf, 0, VK_WHOLE_SIZE }, { C.groups.buf, 0, VK_WHOLE_SIZE }, { C.work.buf, 0, VK_WHOLE_SIZE },
        { C.out.buf, 0, (VkDeviceSize)C.cap_slot * 20u }, { C.out.buf, out_vis(), (VkDeviceSize)C.cap_slot * 4u }, { C.out.buf, out_cnt(), (VkDeviceSize)C.cap_group * 8u },
        { C.seen.buf, 0, VK_WHOLE_SIZE }, { C.pyr.buf, 0, VK_WHOLE_SIZE } };
    VkWriteDescriptorSet w[11];
    for (uint32_t i = 0; i < 11u; i++)
        w[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = i, .descriptorCount = 1,
            .descriptorType = i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, .pBufferInfo = &bi[i] };
    qvkUpdateDescriptorSets(C.d.dev, 11, w, 0, NULL);
    C.s[r->slot].set_at = k; C.s[r->slot].set_gen = C.gen; C.s[r->slot].set_reg = reg->buffers_generation;
    return set;
}
static VkDescriptorSet depth_set(const struct pc_city_cull_rec* r)
{
    uint32_t k = 0;
    for (; k < C.s[r->slot].nz; k++) if (C.s[r->slot].zview[k] == r->depth) return C.s[r->slot].zset[k];
    if (k >= CC_ZSETS) return VK_NULL_HANDLE;
    VkDescriptorImageInfo ii = { C.samp, r->depth, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = C.s[r->slot].zset[k], .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii };
    qvkUpdateDescriptorSets(C.d.dev, 1, &w, 0, NULL);
    C.s[r->slot].zview[k] = r->depth; C.s[r->slot].nz = k + 1u;
    return C.s[r->slot].zset[k];
}

/* the mark could not be drawn: the decisions to come take the pass back (pc_city_cull_gen.inc) */
static int failed(const char* why)
{
    city_cull_gen_result(s_now.pass, 0, why);
    C.cur = NULL;
    return 0;
}

int pc_city_cull_begin(const struct city_cull_view* v)
{
    C.cur = NULL;
    if (!C.ready || v->pass >= CITY_PASS_COUNT) return 0;
    const struct city_cull_table* t = city_cull_gen_mark(v->pass, v->generation);
    if (!t || !t->nslot) return 0;
    s_now = *v; C.cur = t;
    return 1;
}
void pc_city_cull_not_drawn(uint32_t pass, const char* why) { if (C.ready && pass < CITY_PASS_COUNT) city_cull_gen_result(pass, 0, why); C.cur = NULL; }

int pc_city_cull_vk_two_rounds(const struct pc_city_cull_rec* r, const struct city_cull_view* v)
{
    return C.ready && C.gpu && r->depth && (v->flags & CITY_VIEW_OCCLUSION) && v->pass == CITY_PASS_MAIN;
}

static int cull_on_cpu(const struct pc_city_cull_rec* r, const struct city_cull_params* P, const struct city_cull_table* t, const struct pc_city_view* reg)
{
    /* culled in the CPU's own memory (the culler reads back what it wrote; the GPU's is slow to read), then the
     * survivors copied: written once, in order */
    const size_t want = (size_t)t->nslot * 6u + (size_t)t->ngroup * 2u;
    if (want > C.cpu_cap) {
        uint32_t* q = (uint32_t*)realloc(C.cpu, (want + want / 2u) * 4u);
        if (!q) return failed("out of memory");
        C.cpu = q; C.cpu_cap = want + want / 2u;
    }
    uint32_t *cmd = C.cpu, *vis = cmd + (size_t)t->nslot * 5u, *cnt = vis + t->nslot;
    const uint32_t total = city_cull_cpu(P, t, &((const cg_list*)(const void*)t)->s, reg, cmd, vis, cnt);        /* (t is the list's first member) */
    if (C.sm.on == 1) {
        C.win.drawn[s_now.pass] += total;
        for (uint32_t g = 0; g < t->ngroup; g++) for (uint32_t k = 0; k < cnt[g]; k++) C.win.tris_drawn[s_now.pass] += cmd[(size_t)(t->group[g].first + k) * 5u] / 3u;
    }
    if (!total) return 0;
    const VkDeviceSize vo = up((VkDeviceSize)t->nslot * 20u, 256u);
    VkBuffer hb; VkDeviceSize ho;
    uint8_t* h = host_take(r->slot, r->serial, vo + (VkDeviceSize)t->nslot * 4u, C.sb_align > 256u ? C.sb_align : 256u, &hb, &ho);
    if (!h) return failed("out of memory");
    for (uint32_t g = 0; g < t->ngroup; g++) {
        const size_t f = t->group[g].first, m = cnt[g];
        if (C.d.multi_draw) memcpy(h + f * 20u, cmd + f * 5u, m * 20u);
        memcpy(h + vo + f * 4u, vis + f, m * 4u);
    }
    C.last.t = t; C.last.buf = hb; C.last.cmd = ho; C.last.vis = ho + vo; C.last.vis_bytes = (VkDeviceSize)t->nslot * 4u;
    C.last.n = cnt; C.last.c = cmd;
    bar(r->cmd, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_WRITE_BIT, ST_DRAW, VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT);
    return 1;
}

/* (the counted frame) a view's list before anything is culled */
static void count_view(const struct city_cull_table* t, uint32_t pass)
{
    const struct pc_city_view* reg = pc_city_view_get();
    uint64_t tri = 0;
    for (uint32_t i = 0; i < t->nslot; i++) {
        const uint32_t k = t->slot[i].instance, m = k < reg->instance_count ? reg->instances[k].mesh : PC_CITY_NONE;
        if (m < reg->mesh_count) tri += reg->meshes[m].index_count / 3u;
    }
    C.win.tris[pass] += tri;
    C.objects[pass] = t->nslot;
}
/* PS3_PC_CITY_AT="x,y[,r][/x,y[,r]..]" (up to 8 spots, thousandths of the picture's width and height, from the top left; r: how
 * far around, 20): every 20 s (PS3_PC_CITY_AT_S: another time) the log lists the city's pieces whose box lies on that spot, nearest first, and what the culling says to each. A piece
 * that is missing in the picture is in this list, or the city does not have it. */
void (*g_pc_city_say_pipe)(uint32_t pipeline, char* out, size_t n);      /* pc_city_vk.inc */
static void say_spot(const float at[3], const struct city_cull_view* v, const struct city_cull_params* P, const struct city_cull_table* t, const struct pc_city_view* reg)
{
    enum { MOST = 64 };
    struct { float z; uint32_t slot; int x0, y0, x1, y1; } best[MOST]; uint32_t n = 0, all = 0;
    for (uint32_t k = 0; k < t->nslot; k++) {
        const struct city_instance* I = &reg->instances[t->slot[k].instance]; const struct city_mesh* m = &reg->meshes[I->mesh];
        float lo[2] = { 1e30f, 1e30f }, hi[2] = { -1e30f, -1e30f }, z = 1e30f; int behind = 0;
        for (int q = 0; q < 8 && !behind; q++) {
            const float p[3] = { q & 1 ? m->box_max[0] : m->box_min[0], q & 2 ? m->box_max[1] : m->box_min[1], q & 4 ? m->box_max[2] : m->box_min[2] };
            float w[3], c[4];
            for (int a = 0; a < 3; a++) w[a] = dot3(I->world[a], p) + (I->world[a][3] - P->cam[a]);
            for (int a = 0; a < 4; a++) c[a] = dot3(P->row[a], w) + P->row[a][3];
            if (!(c[3] > 1.0f)) { behind = 1; break; }
            for (int a = 0; a < 2; a++) { const float s = 1000.0f * (P->port[a] + (0.5f + 0.5f * c[a] / c[3]) * P->port[2 + a]) / (float)(P->p[2 + a] ? P->p[2 + a] : 1u); if (s < lo[a]) lo[a] = s; if (s > hi[a]) hi[a] = s; }
            if (c[3] < z) z = c[3];
        }
        if (behind || at[0] < lo[0] - at[2] || at[0] > hi[0] + at[2] || at[1] < lo[1] - at[2] || at[1] > hi[1] + at[2]) continue;
        all++;
        if (n == MOST && z >= best[n - 1].z) continue;
        uint32_t i = n < MOST ? n++ : MOST - 1u;
        while (i && best[i - 1].z > z) { best[i] = best[i - 1]; i--; }
        best[i].z = z; best[i].slot = k; best[i].x0 = (int)lo[0]; best[i].y0 = (int)lo[1]; best[i].x1 = (int)hi[0]; best[i].y1 = (int)hi[1];
    }
    fprintf(stderr, "[city-at] %u pieces at %.0f,%.0f (+- %.0f), the camera at %.1f %.1f %.1f, factor on the distances %.3f, generation %u:\n", all, at[0], at[1], at[2], P->cam[0], P->cam[1], P->cam[2], P->eye[3], v->generation);
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t k = t->slot[best[i].slot].instance; const struct city_instance* I = &reg->instances[k]; const struct city_mesh* m = &reg->meshes[I->mesh];
        float S[3]; for (int a = 0; a < 3; a++) S[a] = dot3(I->world[a], m->sphere) + (I->world[a][3] - P->eye[a]);
        const uint32_t b = m->material < reg->material_count ? reg->bucket_of[v->pass][m->material] : PC_CITY_NONE;
        char pipe[160] = "";
        if (g_pc_city_say_pipe && b < reg->bucket_count[v->pass]) g_pc_city_say_pipe(reg->buckets[v->pass][b].pipeline, pipe, sizeof pipe);
        fprintf(stderr, "[city-at] %7.0f away, box %d,%d-%d,%d: instance %u mesh %u (%u triangles) material %u bucket %u flags %08X mesh flags %08X | drawn from %.0f to %.0f, is %.0f | life %u-%u %s | the culling: band %d | at %.1f %.1f %.1f size %.0f | %s\n",
                best[i].z, best[i].x0, best[i].y0, best[i].x1, best[i].y1, k, I->mesh, m->index_count / 3u, m->material, b, I->flags, m->flags, I->fade_near, I->fade_far, sqrtf(dot3(S, S)),
                reg->life[k][v->pass].from, reg->life[k][v->pass].until, city_life_has(&reg->life[k][v->pass], v->generation) ? "now" : "NOT NOW", city_cull_one(P, m, I),
                I->world[0][3], I->world[1][3], I->world[2][3], m->sphere[3], pipe);
    }
}
static void say_at(const struct city_cull_view* v, const struct city_cull_params* P, const struct city_cull_table* t, const struct pc_city_view* reg)
{
    static int want = -1, every; static float at[8][3]; static time_t last;
    if (want < 0) {
        const char *e = getenv("PS3_PC_CITY_AT"), *s = getenv("PS3_PC_CITY_AT_S");
        every = s && atoi(s) > 0 ? atoi(s) : 20; last = time(NULL);
        for (want = 0; e && want < 8; want++) {
            at[want][2] = 20.0f;
            if (sscanf(e, "%f,%f,%f", &at[want][0], &at[want][1], &at[want][2]) < 2) break;
            if ((e = strchr(e, '/')) != NULL) e++;
        }
    }
    if (!want || v->pass != CITY_PASS_MAIN || time(NULL) - last < every) return;
    last = time(NULL);
    for (int i = 0; i < want; i++) say_spot(at[i], v, P, t, reg);
}
/* PS3_PC_CITY_PUSH=<n> (a test; 0): the city's picture n depth steps farther away. What the old path lays on it and then shows
 * again was lost to a depth of the city that is not quite the old path's. The depth-first draws have it too. */
float pc_city_push(void)
{
    static float s = -1.0f;
    if (s < 0.0f) { const char* e = getenv("PS3_PC_CITY_PUSH"); s = e ? (float)atof(e) : 0.0f; if (!(s >= 0.0f && s < 1e6f)) s = 0.0f; }
    return s;
}
int pc_city_cull_vk_cull(const struct pc_city_cull_rec* r, const struct city_cull_view* v, uint32_t round)
{
    memset(&C.last, 0, sizeof C.last);
    const struct city_cull_table* const t = C.cur;
    if (!C.ready || r->slot >= CC_SLOTS || v->pass >= CITY_PASS_COUNT || !t) return 0;
    slot_begin(r->slot, r->serial);
    if (round <= 1u) {
        s_now = *v; C.n_views++;
        if (C.sm.on == 1) count_view(t, v->pass);
    }
    if (!C.synced || C.sync_serial != r->serial) {
        C.synced = 1; C.sync_serial = r->serial;
        pc_city_vk_sync(r->cmd);
        bar(r->cmd, ST_TR, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT);
    }
    C.n_rounds++;
    const struct pc_city_view* reg = pc_city_view_get();
    struct pc_city_vk_buffers vb;
    if (!pc_city_vk_buffers_get(&vb)) return failed("the registry has no buffers");
    if (C.gpu && list_upload(r, reg, v->pass, t)) return failed("out of memory");
    struct city_cull_params P;
    city_cull_params_make(&P, v, r->port, r->w, r->h, r->samples, reg, t, v->pass * C.cap_slot, v->pass * C.cap_group);
    if (round <= 1u) say_at(v, &P, t, reg);
    if (!C.gpu) return cull_on_cpu(r, &P, t, reg);

    if (round && buf_need(&C.pyr, (VkDeviceSize)city_cull_pyramid_floats(r->w, r->h) * 4u, SB, r->serial) < 0) return failed("out of memory");
    VkBuffer hb; VkDeviceSize ho;
    uint8_t* h = host_take(r->slot, r->serial, sizeof P, C.ub_align, &hb, &ho);
    if (!h) return failed("out of memory");
    memcpy(h, &P, sizeof P);
    const VkDescriptorSet set = the_set(r, reg, &vb), zs = round == 2u ? depth_set(r) : VK_NULL_HANDLE;
    if (!set || (round == 2u && !zs)) return failed("out of descriptor sets");
    if (C.seen_new && round) {
        qvkCmdFillBuffer(r->cmd, C.seen.buf, 0, VK_WHOLE_SIZE, 0);
        bar(r->cmd, ST_TR, VK_ACCESS_TRANSFER_WRITE_BIT, ST_CS, AC_RW);
        C.seen_new = 0;
    }
    if (!qdiic) {       /* no count from the GPU: what is not written draws nothing */
        qvkCmdFillBuffer(r->cmd, C.out.buf, 0, (VkDeviceSize)t->nslot * 20u, 0);
        bar(r->cmd, ST_TR, VK_ACCESS_TRANSFER_WRITE_BIT, ST_CS, AC_RW);
    }
    const uint32_t dyn = (uint32_t)ho;
    qvkCmdBindDescriptorSets(r->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, C.pl, 0, 1, &set, 1, &dyn);
    uint32_t pc[2] = { round, 0 };
    if (round == 2u) {
        qvkCmdBindDescriptorSets(r->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, C.pl, 1, 1, &zs, 0, NULL);
        for (uint32_t l = 0; l < P.c[3]; l = l ? l + 4u : 4u) {     /* levels 0-3 from the depth, then four from the last one */
            const uint32_t lw = (P.p[0] + (1u << l) - 1u) >> l, lh = (P.p[1] + (1u << l) - 1u) >> l;
            pc[1] = l ? l - 1u : 0u;
            qvkCmdBindPipeline(r->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, C.pipe[l ? PL_PYRN : PL_PYR0]);
            qvkCmdPushConstants(r->cmd, C.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, pc);
            qvkCmdDispatch(r->cmd, (lw + 7u) / 8u, (lh + 7u) / 8u, 1);
            bar(r->cmd, ST_CS, VK_ACCESS_SHADER_WRITE_BIT, ST_CS, AC_RW);
        }
    }
    const uint32_t by_slot = (t->nslot + 63u) / 64u;
    const uint32_t groups[5] = { by_slot, (P.c[1] + 63u) / 64u, 1u, (t->ngroup + 63u) / 64u, by_slot };
    pc[1] = 0;
    qvkCmdPushConstants(r->cmd, C.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, pc);
    for (int k = 0; k < 5; k++) {
        qvkCmdBindPipeline(r->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, C.pipe[PL_CULL + k]);
        qvkCmdDispatch(r->cmd, groups[k], 1, 1);
        if (k < 4) bar(r->cmd, ST_CS, VK_ACCESS_SHADER_WRITE_BIT, ST_CS, AC_RW);
    }
    bar(r->cmd, ST_CS, VK_ACCESS_SHADER_WRITE_BIT, ST_DRAW | ST_TR, VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT);
    C.last.t = t; C.last.buf = C.out.buf; C.last.cmd = 0; C.last.vis = out_vis(); C.last.cnt = out_cnt(); C.last.vis_bytes = (VkDeviceSize)C.cap_slot * 4u;
    /* the counted frame's numbers (pc_city_cull_frame reads them when that frame has left the GPU: nobody waits) */
    if (C.sm.on == 1 && C.rb.buf) {
        const uint32_t need = t->ngroup + t->nslot * 5u;
        if (C.sm.n == CC_RBR || C.sm.used + need > CC_RB || C.sm.usedg + t->ngroup > CC_RBG) C.win.missed++;
        else {
            const VkBufferCopy cp[2] = { { out_cnt(), (VkDeviceSize)C.sm.used * 4u, (VkDeviceSize)t->ngroup * 4u },
                                         { 0, (VkDeviceSize)(C.sm.used + t->ngroup) * 4u, (VkDeviceSize)t->nslot * 20u } };
            qvkCmdCopyBuffer(r->cmd, C.out.buf, C.rb.buf, 2, cp);
            bar(r->cmd, ST_TR, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
            C.sm.r[C.sm.n].first = C.sm.used; C.sm.r[C.sm.n].cmd = C.sm.used + t->ngroup; C.sm.r[C.sm.n].g0 = C.sm.usedg;
            C.sm.r[C.sm.n].n = t->ngroup; C.sm.r[C.sm.n++].pass = v->pass;
            for (uint32_t g = 0; g < t->ngroup; g++) C.sm.gfirst[C.sm.usedg + g] = t->group[g].first;
            C.sm.used += need; C.sm.usedg += t->ngroup;
        }
    }
    return 1;
}

/* one draw group: all its draws, or only the near bands' */
static void group_draw(const struct pc_city_cull_rec* r, uint32_t g, int near_only)
{
    const struct city_cull_group* G = &C.last.t->group[g];
    const VkDeviceSize at = C.last.cmd + (VkDeviceSize)G->first * 20u;
    const uint32_t ci = near_only ? C.last.t->ngroup + g : g;
    if (!C.last.n && qdiic) {
        qdiic(r->cmd, C.last.buf, at, C.last.buf, C.last.cnt + (VkDeviceSize)ci * 4u, G->cap < C.max_draws ? G->cap : C.max_draws, 20);
        C.n_calls++;
        return;
    }
    const uint32_t n = C.last.n ? C.last.n[ci] : G->cap;
    if (!C.d.multi_draw) {      /* the CPU culled: its commands are readable here */
        const uint32_t* c = C.last.c + (size_t)G->first * 5u;
        for (uint32_t k = 0; k < n; k++, c += 5) qvkCmdDrawIndexed(r->cmd, c[0], c[1], c[2], (int32_t)c[3], c[4]);
        C.n_calls += n;
        return;
    }
    for (uint32_t k = 0; k < n; ) {
        const uint32_t m = n - k < C.max_draws ? n - k : C.max_draws;
        qvkCmdDrawIndexedIndirect(r->cmd, C.last.buf, at + (VkDeviceSize)k * 20u, m, 20);
        C.n_calls++; k += m;
    }
}

void pc_city_cull_vk_draw(const struct pc_city_cull_rec* r, const struct city_cull_view* v, uint32_t round)
{
    const struct city_cull_table* t = C.last.t;
    if (!t) return;
    /* depth first: the near bands of the opaque groups. Round 2 has only what just came into sight: not worth it */
    if (v->pass == CITY_PASS_MAIN && round != 2u && (qdiic || C.last.n) && zfirst_on()) {
        int bound = -1;
        for (uint32_t g = 0; g < t->ngroup; g++) {
            /* (a wall pushed back would fail its own unmoved depth) */
            if ((t->group[g].state & (CITY_GROUP_ALPHATEST | CITY_INST_OFFSET)) || (C.last.n && !C.last.n[t->ngroup + g])) continue;
            const int two = (t->group[g].state & CITY_GROUP_TWOSIDED) != 0;
            if (two != bound) { if (!C.zops->bind(r->cmd, (uint32_t)two, C.last.buf, C.last.vis, C.last.vis_bytes)) break; bound = two; C.n_binds++; }
            group_draw(r, g, 1);
        }
    }
    if (!pc_city_vk_bind_pass(r->cmd, v->pass, C.last.buf, C.last.vis, C.last.vis_bytes)) { failed("the registry cannot bind the pass"); return; }
    uint32_t bucket = PC_CITY_NONE, sref = 0xFFFFFFFFu, ok = 0, left = 0; int off = -1;
    for (uint32_t g = 0; g < t->ngroup; g++) {
        const struct city_cull_group* G = &t->group[g];
        if (C.last.n && !C.last.n[g]) continue;
        if (G->bucket != bucket) {
            bucket = G->bucket; C.n_binds++;
            ok = pc_city_vk_bind_bucket(r->cmd, v->pass, bucket) != 0;
            sref = 0xFFFFFFFFu; off = -1;       /* a pipeline with fixed values may have replaced them */
        }
        if (!ok) { C.n_left++; left++; continue; }
        const uint32_t s = v->flags & CITY_VIEW_STENCIL ? (G->state >> CITY_INST_STENCIL_SHIFT) & 0xE0u : r->stencil & 0xFFu;
        if (s != sref) { qvkCmdSetStencilReference(r->cmd, VK_STENCIL_FACE_FRONT_AND_BACK, s); sref = s; }
        const int o = (G->state & CITY_INST_OFFSET) != 0;
        if (o != off && v->pass == CITY_PASS_MAIN)      /* (a wall seen from both sides may be the one in front: it stays) */
            qvkCmdSetDepthBias(r->cmd, r->bias_const + pc_city_push() + (o && !(G->state & CITY_GROUP_TWOSIDED) ? PC_BACKING_STEPS : 0.0f), 0.0f, r->bias_slope);
        else if (o != off) qvkCmdSetDepthBias(r->cmd, o ? r->obj_const : r->bias_const, 0.0f, o ? r->obj_slope : r->bias_slope);
        off = o;
        group_draw(r, g, 0);
    }
    if (left) failed("a bucket's pipeline is not there");
    else city_cull_gen_result(v->pass, 1, "");
}

int pc_city_cull_counted(struct pc_city_counted* out) { *out = C.counted; return C.counted.serial != 0; }
/* a frame is over: what it drew; every 30 s the one line that says whether the city is worth being on */
static void count_frame(uint32_t serial)
{
    const time_t now = time(NULL);
    uint32_t old[2]; pc_city_drew_get(old);
    const uint64_t calls = C.n_calls - C.was_calls, views = C.n_views - C.was_views;
    C.was_calls = C.n_calls; C.was_views = C.n_views;
    const int world = views || old[0] > 100u;           /* (else a menu, a loading picture) */
    if (world) {
        C.win.old[0] += old[0]; C.win.old[1] += old[1]; C.win.calls += calls; C.win.views += views; C.win.frames++;
        if (views) C.alone.frames = 0;
        else {
            if (!C.alone.frames++) C.alone.old[0] = C.alone.old[1] = 0;
            C.alone.old[0] += old[0]; C.alone.old[1] += old[1];
            if (C.alone.frames >= 30u) {
                for (int k = 0; k < 2; k++) C.counted.alone[k] = (uint32_t)(C.alone.old[k] / C.alone.frames);
                C.counted.alone_frames = C.alone.frames;
            }
        }
    }
    if (C.sm.on == 1) C.sm.on = 2;                      /* the counted frame */
    if (C.sm.on == 2 && serial - C.sm.serial > CC_SLOTS) {      /* and it has left the GPU */
        const uint32_t* w = (const uint32_t*)(const void*)C.rb.ptr;
        for (uint32_t k = 0; k < C.sm.n; k++) for (uint32_t g = 0; g < C.sm.r[k].n; g++) {
            const uint32_t p = C.sm.r[k].pass, at = C.sm.r[k].cmd + C.sm.gfirst[C.sm.r[k].g0 + g] * 5u, most = at < CC_RB ? (CC_RB - at) / 5u : 0u;
            uint32_t n = w[C.sm.r[k].first + g];
            if (n > most) n = most;                     /* (a frame that never got to the card: whatever lies there) */
            const uint32_t* c = w + at;
            C.win.drawn[p] += n;
            for (uint32_t q = 0; q < n; q++) C.win.tris_drawn[p] += c[5u * q] / 3u;
        }
        C.sm.on = 0; C.win.samples++;
    }
    if (!C.sm.on) {
        struct pc_city_counted* o = &C.counted;
        const double s = C.win.samples ? 1.0 / C.win.samples : 0.0, f = C.win.frames ? 1.0 / C.win.frames : 0.0;
        if (C.win.samples && C.win.frames) {
            o->serial = serial; o->frames = C.win.frames; o->samples = C.win.samples; o->missed = C.win.missed; o->calls = (double)C.win.calls * f; o->views = (double)C.win.views * f;
            for (int k = 0; k < 2; k++) {
                o->old[k] = (uint32_t)((double)C.win.old[k] * f + 0.5); o->objects[k] = C.win.views ? C.objects[k] : 0u;
                o->drawn[k] = (double)C.win.drawn[k] * s; o->tris[k] = (double)C.win.tris[k] * s; o->tris_drawn[k] = (double)C.win.tris_drawn[k] * s;
            }
        }
        if (!C.win_at) C.win_at = now;
        if (now - C.win_at >= CC_LINE_S) {
            if (C.win.frames && C.win.samples)
                fprintf(stderr, "[city] a frame (mean of %u)%s: draws by the game's path %u, %u of them shadow maps; without the city it made %u, %u of them shadow maps (mean of %u) | "
                        "the city: %u objects of the picture + %u of the shadow maps, %.0f + %.0f drawn with %.1f calls in %.2f views%s | "
                        "triangles: %.2f M + %.2f M before culling, %.2f M + %.2f M drawn\n",
                        o->frames, pc_city_live() ? "" : " (switched off)", o->old[0], o->old[1], o->alone[0], o->alone[1], o->alone_frames,
                        o->objects[CITY_PASS_MAIN], o->objects[CITY_PASS_SHADOW], o->drawn[CITY_PASS_MAIN], o->drawn[CITY_PASS_SHADOW], o->calls, o->views, o->missed ? " (not all counted)" : "",
                        o->tris[CITY_PASS_MAIN] / 1e6, o->tris[CITY_PASS_SHADOW] / 1e6, o->tris_drawn[CITY_PASS_MAIN] / 1e6, o->tris_drawn[CITY_PASS_SHADOW] / 1e6);
            C.win_at = now; memset(&C.win, 0, sizeof C.win);
        }
        if (now - C.sm.at >= CC_COUNT_S && world) { C.sm.at = now; C.sm.used = C.sm.usedg = C.sm.n = 0; C.sm.serial = serial; C.sm.on = 1; }      /* the frame that begins */
    }
}

void pc_city_cull_frame(uint32_t serial)
{
    if (!C.ready) { __atomic_store_n(&GS.settled, serial, __ATOMIC_RELEASE); return; }     /* nothing is drawn here */
    city_cull_gen_frame(pc_city_view_get(), serial);
    count_frame(serial);
    if (serial % 600u == 0u && C.n_views) {
        static uint64_t p[10];
        const uint64_t now[10] = { C.n_views, C.n_rounds, C.n_calls, C.n_binds, C.n_left, GS.n_new, C.n_oom, C.n_upload, GS.n_missed, GS.n_evicted };
        const struct city_cull_table *a = &G[0].build, *b = &G[1].build;
        const double f = 600.0;
        CLOG("per frame: views %.2f, culls %.2f, draw calls %.1f, binds %.1f, groups left out %.2f; %llu new draw lists, %llu copied, %llu marks without theirs, %llu given up early; out of memory %llu | "
             "main %u objects in %u groups, shadow %u in %u; GPU memory %.1f MB\n",
             (double)(now[0] - p[0]) / f, (double)(now[1] - p[1]) / f, (double)(now[2] - p[2]) / f, (double)(now[3] - p[3]) / f, (double)(now[4] - p[4]) / f,
             (unsigned long long)(now[5] - p[5]), (unsigned long long)(now[7] - p[7]), (unsigned long long)(now[8] - p[8]), (unsigned long long)(now[9] - p[9]),
             (unsigned long long)(now[6] - p[6]), a->nslot, a->ngroup, b->nslot, b->ngroup,
             (double)(C.slots.size + C.groups.size + C.work.size + C.out.size + C.seen.size + C.pyr.size) / 1048576.0);
        memcpy(p, now, sizeof p);
    }
}
#endif /* PS3RECOMP_RSX_VULKAN */
