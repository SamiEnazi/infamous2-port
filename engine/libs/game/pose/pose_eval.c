/* pose_eval.c -- one character's pose, from its request (pc_pose.h) to the matrices: the clips sampled and blended four joints at a
 * time over host tables (pose_rig.h, pose_bake.h), the rig's program thinned to what the result needs, the matrices.
 * Cost: O(joints of the level of detail x clips) for the blend tree, O(joints) for the rest; nothing here depends on how many
 * characters there are.
 *
 * The rare steps (hands to a weapon, a look-at, a spring, a hanging chain: only for characters the game has values for) are
 * job218_ops.h's functions, which read the game's values where they lie.
 * Built three times: here AVX2 + FMA3, pose_eval_avx.c AVX, pose_eval_v2.c SSE4.1; pose_system.c picks one for the whole run (the
 * tables belong to the one that is picked).
 * Same picture as job 218, not the same bits: a clip is mixed between whole frames, sums run in another order. */
#if !defined(NJ_V2) && defined(__clang__)
#pragma clang attribute push(__attribute__((target("avx2,fma,sse4.1,bmi,bmi2,popcnt"))), apply_to = function)
#define PP_PUSHED 1
#ifndef __FMA__
#define __FMA__ 1
#endif
#elif defined(NJ_AVX1) && defined(__clang__)
#pragma clang attribute push(__attribute__((target("avx,sse4.2,popcnt"))), apply_to = function)
#define PP_PUSHED 1
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <immintrin.h>
#include "pc_pose.h"
/* job218's steps find a joint through the rig's order */
#define ANIM_SLOT(a, i) (a)->slot[i]
#define ANIM_MORE const uint16_t* slot;
#include "../../spurs/native_jobs/job218_clip.h"

#ifndef PP_API
#define PP_API pp_api_v3
#endif
#define PP_CSR 0x9FC0u               /* round to nearest, denormals are zero */
#if defined(_WIN32)
#define PP_TLS __declspec(thread)
#define pp_alloc(n) _aligned_malloc((n), 64)
#define pp_free _aligned_free
#else
#define PP_TLS __thread
#define pp_alloc(n) aligned_alloc(64, ((n) + 63) & ~(size_t)63)
#define pp_free free
#endif
#define PP_COUNT(f, v) __atomic_add_fetch(&g_pp_count.f, (uint64_t)(v), __ATOMIC_RELAXED)

/* a thread's working memory: grows to the biggest character seen, kept */
typedef struct { uint8_t* p; size_t n; } room;
static uint8_t* room_for(room* r, size_t n)
{
    if (r->n < n) {
        if (r->p) pp_free(r->p);
        n += n / 4; r->p = (uint8_t*)pp_alloc(n); r->n = r->p ? n : 0;
        if (r->p) memset(r->p, 0, n);
    }
    return r->p;
}
#include "pose_rig.h"
#include "pose_bake.h"

/* ---- a pose: fours of joints in the rig's order, number k of the four in one register ---- */
typedef struct { v4 q[4], t[3], s[3]; } quad;
typedef struct { quad* g; float *w, *ch, *cw; int full; } qpose;       /* w: a weight 0 .. 1 a joint (full: all 1, w is not filled), ch, cw a channel */
typedef struct {
    pp_req* q; const pp_io* io; pp_rig* r; const pp_plan* p;
    float px; uint32_t seen, leaves; int whole, straight;                /* far: whole frames only; the straight way between two turns */
    uint64_t roams[PP_MAX_JOINTS / 64];                              /* the rig's roams as this pose's plan has them: another thread may note more meanwhile */
} ctx;
#define PP_AGAIN 100
static PP_TLS room t_slot[PP_MAX_LEAVES + 1], t_work, t_out;

SI uint32_t up4_(uint32_t x) { return (x + 3) & ~3u; }
static int slot_pose(const pp_rig* r, uint32_t d, qpose* o)
{
    const uint32_t nu = up4_(r->NU) + 4;
    uint8_t* p = room_for(&t_slot[d], sizeof(quad) * r->G + 16 * r->G + 8 * nu);
    if (!p) return 0;
    o->g = (quad*)p; o->w = (float*)(p + sizeof(quad) * r->G); o->ch = o->w + 4 * r->G; o->cw = o->ch + nu; o->full = 0;
    return 1;
}
static void fill_weights(const ctx* c, qpose* o)
{
    if (!o->full) return;
    for (uint32_t i = 0; i < c->p->ngroup; i++) _mm_storeu_ps(o->w + 4 * c->p->group[i], F1(1));
    o->full = 0;
}

/* job218's form (a joint after the other, by number, weights in bytes) and back: for the rare touches and layers */
static void to_aos(const ctx* c, const qpose* q, pose* o)
{
    const pp_rig* r = c->r;
    for (uint32_t i = 0; i < c->p->ngroup; i++) {
        const uint32_t g = c->p->group[i]; quad z = q->g[g]; v4 t3 = F1(1), s3 = F1(1);
        _MM_TRANSPOSE4_PS(z.q[0], z.q[1], z.q[2], z.q[3]); _MM_TRANSPOSE4_PS(z.t[0], z.t[1], z.t[2], t3); _MM_TRANSPOSE4_PS(z.s[0], z.s[1], z.s[2], s3);
        const v4 t[4] = { z.t[0], z.t[1], z.t[2], t3 }, s[4] = { z.s[0], z.s[1], z.s[2], s3 };
        for (uint32_t k = 0; k < 4; k++) {
            const uint32_t j = r->joint[4 * g + k];
            if (j == 0xFFFF) continue;
            o->j[j].q = z.q[k]; o->j[j].t = t[k]; o->j[j].s = s[k];
            o->jw[j] = q->full ? 255 : (uint8_t)(q->w[4 * g + k] * 255.0f + 0.5f);
        }
    }
    for (uint32_t i = 0; i < r->NU; i++) { o->ch[i] = q->ch[i]; o->cw[i] = q->full ? 255 : (uint8_t)(q->cw[i] * 255.0f + 0.5f); }
    o->full = q->full;
}
static void from_aos(const ctx* c, const pose* o, qpose* q)
{
    const pp_rig* r = c->r;
    for (uint32_t i = 0; i < c->p->ngroup; i++) {
        const uint32_t g = c->p->group[i]; jnt x[4]; float w[4];
        for (uint32_t k = 0; k < 4; k++) { const uint32_t j = r->joint[4 * g + k]; x[k] = j == 0xFFFF ? s_idj : o->j[j]; w[k] = j == 0xFFFF ? 1.0f : o->jw[j] * (1.0f / 255.0f); }
        quad* z = &q->g[g]; v4 a = x[3].q, b = x[3].t, d = x[3].s;
        z->q[0] = x[0].q; z->q[1] = x[1].q; z->q[2] = x[2].q; _MM_TRANSPOSE4_PS(z->q[0], z->q[1], z->q[2], a); z->q[3] = a;
        z->t[0] = x[0].t; z->t[1] = x[1].t; z->t[2] = x[2].t; _MM_TRANSPOSE4_PS(z->t[0], z->t[1], z->t[2], b);
        z->s[0] = x[0].s; z->s[1] = x[1].s; z->s[2] = x[2].s; _MM_TRANSPOSE4_PS(z->s[0], z->s[1], z->s[2], d);
        _mm_storeu_ps(q->w + 4 * g, _mm_loadu_ps(w));
    }
    for (uint32_t i = 0; i < r->NU; i++) { q->ch[i] = o->ch[i]; q->cw[i] = o->cw[i] * (1.0f / 255.0f); }
    for (uint32_t i = r->NU; i < up4_(r->NU); i++) q->ch[i] = q->cw[i] = 0;
    q->full = o->full;
}
static int touch_aos(const ctx* c, pose* o, uint32_t mirrored, uint32_t swapped, uint32_t ntouch, uint32_t touch)
{
    const pp_rig* r = c->r; const pp_req* q = c->q;
    if (swapped && r->swap_ && !swaps(o, r->swap_, r->end)) return PP_NO_RIG;
    for (uint32_t i = 0; i < ntouch; i++) {
        const uint32_t at = q->touch_at + 2 * (touch + i);
        if (at + 2 > q->data_size) return PP_NO_STEP;
        const uint32_t to = q->touch + RU(q->data + at);
        if (to < q->data_size) touches(o, q->data + to, q->data + q->data_size, q->now);
    }
    if (mirrored) mirror(o, r->mirror_, r->nmirror);
    return 0;
}

/* the switch channels: each becomes 0 or 1 and silences the joints of its list (the ones their other halves, in a mirrored clip) */
static void switch_joints(const ctx* c, qpose* o, int mirrored)
{
    const pp_rig* r = c->r; const uint8_t* e = r->switch_;
    for (uint32_t i = 0; i < r->nswitch; i++, e += 20) {
        const uint32_t ci = RU(e);
        if (ci >= r->NU) continue;
        const int off = 0.99f > o->ch[ci]; const uint32_t most = off ? 2 : 6, have = off ? e[3] : e[2], n = have < most ? have : most; const uint8_t* l = e + (off ? 16 : 4);
        for (uint32_t k = 0; k < n; k++) {
            uint32_t j = RU(l + 2 * k);
            if (j >= r->N) continue;
            if (mirrored) j = r->twin[j];
            fill_weights(c, o); o->w[r->slot[j]] = 0;
        }
        o->ch[ci] = off ? 0.0f : 1.0f;
    }
}
static void swap_channels(const ctx* c, qpose* o)
{
    const pp_rig* r = c->r;
    for (const uint8_t* e = r->swap_; e && e + 8 <= r->end && e[0] == 1; e += 8) {
        const uint32_t a = RU(e + 4), b = RU(e + 6);
        if (a >= r->NU || b >= r->NU) continue;
        const float sg = a == b || e[3] ? -1.0f : 1.0f, x = o->ch[a], y = o->ch[b], w = o->cw[a];
        o->ch[a] = y * sg; o->ch[b] = x * sg; o->cw[a] = o->cw[b]; o->cw[b] = w;
    }
}

SI void unpack(const int16_t* p, v4 o[4])
{
    const __m128i a = _mm_loadu_si128((const __m128i*)p), b = _mm_loadu_si128((const __m128i*)(p + 8));
    o[0] = _mm_cvtepi32_ps(_mm_cvtepi16_epi32(a)); o[1] = _mm_cvtepi32_ps(_mm_cvtepi16_epi32(_mm_srli_si128(a, 8)));
    o[2] = _mm_cvtepi32_ps(_mm_cvtepi16_epi32(b)); o[3] = _mm_cvtepi32_ps(_mm_cvtepi16_epi32(_mm_srli_si128(b, 8)));
}
SI void unit4(v4 q[4])
{
    const v4 n = _mm_div_ps(F1(1), _mm_sqrt_ps(_mm_max_ps(mad(q[3], q[3], mad(q[2], q[2], mad(q[1], q[1], mul4(q[0], q[0])))), F1(1e-20f))));
    for (int k = 0; k < 4; k++) q[k] = mul4(q[k], n);
}
/* a clip from its rows: two mixed by `f`, or one */
static void leaf_rows(const ctx* c, const pp_bake* b, uint32_t row, float f, qpose* o)
{
    const pp_plan* p = c->p; const uint32_t G = b->G, NU = b->NU; const v4 F = F1(f);
    const int16_t *A = b->q + (size_t)row * G * 16, *B = A + (f > 0 ? (size_t)G * 16 : 0);
    for (uint32_t i = 0; i < p->ngroup; i++) {
        const uint32_t g = p->group[i]; quad* z = &o->g[g]; v4 x[4], y[4];
        unpack(A + 16 * g, x);
        if (f > 0) { unpack(B + 16 * g, y); for (int k = 0; k < 4; k++) x[k] = mad(sub4(y[k], x[k]), F, x[k]); unit4(x); }
        else for (int k = 0; k < 4; k++) x[k] = mul4(x[k], F1(1.0f / 32767.0f));
        for (int k = 0; k < 4; k++) z->q[k] = x[k];
        for (int k = 0; k < 3; k++) { z->t[k] = _mm_loadu_ps(b->t0[g] + 4 * k); z->s[k] = _mm_loadu_ps(b->s0[g] + 4 * k); }
    }
    for (uint32_t i = 0; i < b->nt; i++) {
        const float *u = b->t[(size_t)row * b->nt + i], *v = f > 0 ? u + 12 * b->nt : u; quad* z = &o->g[b->tg[i]];
        for (int k = 0; k < 3; k++) { const v4 m = _mm_loadu_ps(u + 4 * k); z->t[k] = mad(sub4(_mm_loadu_ps(v + 4 * k), m), F, m); }
    }
    for (uint32_t i = 0; i < b->ns; i++) {
        const float *u = b->s[(size_t)row * b->ns + i], *v = f > 0 ? u + 12 * b->ns : u; quad* z = &o->g[b->sg[i]];
        for (int k = 0; k < 3; k++) { const v4 m = _mm_loadu_ps(u + 4 * k); z->s[k] = mad(sub4(_mm_loadu_ps(v + 4 * k), m), F, m); }
    }
    const float *u = b->ch + (size_t)row * NU, *v = f > 0 ? u + NU : u;
    for (uint32_t i = 0; i < NU; i += 4) { const v4 m = _mm_loadu_ps(u + i); _mm_storeu_ps(o->ch + i, mad(sub4(_mm_loadu_ps(v + i), m), F, m)); _mm_storeu_ps(o->cw + i, _mm_loadu_ps(b->cw + i)); }
    o->full = b->full;
    if (!b->full) for (uint32_t i = 0; i < p->ngroup; i++) { const uint32_t g = p->group[i]; _mm_storeu_ps(o->w + 4 * g, _mm_loadu_ps(b->w + 4 * g)); }
}
static pp_bake* leaf_bake(const ctx* c, const pp_leaf* L, const clip_at* k)
{
    if (!g_pp_bake || L->ntouch) return NULL;
    pp_bake* b = bake_find(L->clip, k->set, c->r->perm, L->mirror, k);
    if (!b) bake_want(c->r, L->clip, k->set, L->mirror);
    else if (k->set + 2 < k->sets && k->f + 15 > k->n) {             /* the next one ahead of its time */
        const uint32_t h = bake_hash(L->clip, k->set + 1, c->r->perm, L->mirror); int there = 0;
        for (uint32_t i = 0; i < 16 && !there; i++) { const pp_bake* o = __atomic_load_n(&s_bake[(h + i) & (BAKE_SLOTS - 1)], __ATOMIC_ACQUIRE); there = o && o->clip == L->clip && o->set == k->set + 1 && o->perm == c->r->perm && o->mirror == L->mirror; }
        if (!there) bake_want(c->r, L->clip, k->set + 1, L->mirror);
    }
    return b;
}
/* what bake_make finds out about a whole clip, for one frame of one that is not unpacked (yet): joints it puts far from where they
 * rest (a thing held, a target). 1 = one the plans so far may have left at its parent */
static int carried_off(const ctx* c, const pose* a)
{
    pp_rig* r = c->r; int more = 0;
    for (uint32_t j = 0; j < r->N; j++) {
        if (!r->cls[j]) continue;
        const float most = r->cls[j] < PP_CLASSES - 1 ? s_class_reach[r->cls[j]] * 0.7f : 3.0f;
        const v4 d = sub4(a->j[j].t, r->rest[j].t), e = mul4(d, d);
        if (_mm_cvtss_f32(e) + _mm_cvtss_f32(SPL(e, 1)) + _mm_cvtss_f32(SPL(e, 2)) <= most * most || HAS(c->roams, j)) continue;
        more = 1; __atomic_or_fetch(&r->roams[j >> 6], 1ull << (j & 63), __ATOMIC_RELAXED);
    }
    return more;
}
static int leaf(ctx* c, const pp_leaf* L, qpose* o)
{
    clip_at k; pp_rig* r = c->r;
    if (!clip_open(c->io, L->clip, L->time, r, &k)) return PP_NO_CLIP;
    if (L->mirror && !r->nmirror) return PP_NO_RIG;
    c->leaves++;
    const pp_bake* b = leaf_bake(c, L, &k);
    if (b) {
        if (b->roam && c->p->lod) {
            uint64_t more = 0;
            for (uint32_t w = 0; w < PP_MAX_JOINTS / 64; w++) { const uint64_t m = b->roams[w] & ~c->roams[w]; if (m) { __atomic_or_fetch(&r->roams[w], m, __ATOMIC_RELAXED); more |= m; } }
            if (more) return PP_AGAIN;                               /* the plan may lack a joint: begin again with it */
        }
        uint32_t row = k.f; float f = k.frac;
        if (c->whole) { row += f >= 0.5f; f = 0; }
        leaf_rows(c, b, row, f, o);
        switch_joints(c, o, L->mirror);
        if (L->swaps) swap_channels(c, o);
        return 0;
    }
    pose a;
    if (!aos_pose(r, &a)) return PP_NO_MEM;
    if (!sample_aos(r, &k, k.f, k.frac, &a)) return PP_NO_CLIP;
    a.full = clip_weights(c->io, &k, r, a.jw, a.cw);
    switches(&a, r->bytes, r->end);
    const int no = touch_aos(c, &a, L->mirror, L->swaps, L->ntouch, L->touch);
    if (no) return no;
    if (c->p->lod && carried_off(c, &a)) return PP_AGAIN;
    from_aos(c, &a, o);
    PP_COUNT(direct, 1);
    return 0;
}

/* ---- pose c into pose b by T, each joint by the two poses' weights (0: that pose has nothing to say) ---- */
SI v4 whole255(v4 w) { return mul4(_mm_cvtepi32_ps(_mm_cvttps_epi32(mad(w, F1(255.0f), F1(0.5f)))), F1(1.0f / 255.0f)); }     /* in steps of 1/255, as the game keeps them */
static void mix_poses(const ctx* c, qpose* b, const qpose* d, float T)
{
    const pp_plan* p = c->p; const v4 t = F1(T), one = F1(1), z = _mm_setzero_ps(); const int fast = b->full && d->full, straight = c->straight;
    for (uint32_t i = 0; i < p->ngroup; i++) {
        const uint32_t g = p->group[i]; quad *x = &b->g[g]; const quad* y = &d->g[g]; v4 s = t, b0 = z, c0 = z;
        if (!fast) {
            const v4 wb = b->full ? one : _mm_loadu_ps(b->w + 4 * g), wc = d->full ? one : _mm_loadu_ps(d->w + 4 * g);
            b0 = _mm_cmpeq_ps(wb, z); c0 = _mm_cmpeq_ps(wc, z);
            if (_mm_movemask_ps(c0) == 15 && !_mm_movemask_ps(b0)) { if (b->full) _mm_storeu_ps(b->w + 4 * g, one); continue; }
            s = share4(wb, wc, t);
            _mm_storeu_ps(b->w + 4 * g, whole255(nmad(wb, s, mad(wc, s, wb))));
        }
        v4 R[4];
        if (straight) {                                              /* far: the straight way between two turns */
            const v4 dot = mad(x->q[3], y->q[3], mad(x->q[2], y->q[2], mad(x->q[1], y->q[1], mul4(x->q[0], y->q[0])))), sg = _mm_and_ps(dot, F1(-0.0f));
            for (int k = 0; k < 4; k++) R[k] = mad(sub4(_mm_xor_ps(y->q[k], sg), x->q[k]), s, x->q[k]);
            unit4(R);
        } else slerp4(x->q, y->q, s, R);
        const int odd = !fast && (_mm_movemask_ps(b0) | _mm_movemask_ps(c0));
        if (!odd) {
            for (int k = 0; k < 4; k++) x->q[k] = R[k];
            for (int k = 0; k < 3; k++) { x->t[k] = mix(x->t[k], y->t[k], s); x->s[k] = mix(x->s[k], y->s[k], s); }
        } else {
#define PICK(a, m, e) _mm_blendv_ps(_mm_blendv_ps((m), (a), c0), (e), b0)
            for (int k = 0; k < 4; k++) x->q[k] = PICK(x->q[k], R[k], y->q[k]);
            for (int k = 0; k < 3; k++) { x->t[k] = PICK(x->t[k], mix(x->t[k], y->t[k], s), y->t[k]); x->s[k] = PICK(x->s[k], mix(x->s[k], y->s[k], s), y->s[k]); }
#undef PICK
        }
    }
    const uint8_t* keep01 = c->r->keep01;
    for (uint32_t i = 0; i < c->r->NU; i += 4) {
        const v4 wb = b->full ? one : _mm_loadu_ps(b->cw + i), wc = d->full ? one : _mm_loadu_ps(d->cw + i), s = share4(wb, wc, t), x = _mm_loadu_ps(b->ch + i), y = _mm_loadu_ps(d->ch + i);
        _mm_storeu_ps(b->ch + i, _mm_blendv_ps(_mm_blendv_ps(mix(x, y, s), x, _mm_cmpeq_ps(wc, z)), y, _mm_cmpeq_ps(wb, z)));
        for (uint32_t k = i; k < i + 4 && k < c->r->NU; k++) if (keep01[k] & 1) b->ch[k] = clampf(b->ch[k], 0, 1);
        _mm_storeu_ps(b->cw + i, whole255(nmad(wb, s, mad(wc, s, wb))));
    }
    b->full = fast;
    PP_COUNT(blends, 1);
}
/* kinds 1 .. 6 (no recording has one): job218's own, over the two poses in its form */
static PP_TLS room t_layer;
static int layer_poses(const ctx* c, qpose* b, const qpose* d, float T, uint32_t kind)
{
    const pp_rig* r = c->r; pose x, y; const uint32_t nj = (r->N + 8) & ~3u, nu = (r->NU + 8) & ~3u;
    uint8_t* p = room_for(&t_layer, sizeof(jnt) * nj + 4 * nu + nj + nu + 16);
    if (!p || !aos_pose(r, &x)) return PP_NO_MEM;
    y.j = (jnt*)p; y.ch = (float*)(p + sizeof(jnt) * nj); y.jw = (uint8_t*)(y.ch + nu); y.cw = y.jw + nj; y.nj = r->N; y.nch = r->NU;
    for (uint32_t j = 0; j < nj; j++) { x.j[j] = y.j[j] = s_idj; x.jw[j] = y.jw[j] = 0; }
    to_aos(c, b, &x); to_aos(c, d, &y);
    layer(&x, &y, T, kind > 4, kind > 2, r->keep01);
    from_aos(c, &x, b);
    return 0;
}

static int node(ctx* c, uint32_t i, uint32_t d, qpose* o);
static int tree(ctx* c, uint32_t e, uint32_t d, qpose* o)
{
    const pp_req* q = c->q; const uint32_t i = e & 0x3FFF;
    if (++c->seen > (uint32_t)q->nl + q->nn || d >= PP_MAX_LEAVES) return PP_NO_TREE;
    if (e & 0x8000) {
        if (i >= q->nl) return PP_NO_TREE;
        return slot_pose(c->r, d, o) ? leaf(c, &q->leaf[i], o) : PP_NO_MEM;
    }
    if (!(e & 0x4000) || i >= q->nn || q->node[i].kind > 6) return PP_NO_TREE;
    const pp_node* n = &q->node[i];
    const int no = node(c, i, d, o);
    if (no || !(n->mirror | n->swaps | n->ntouch)) return no;
    if (n->mirror && !c->r->nmirror) return PP_NO_RIG;
    if (!n->mirror && !n->ntouch) { swap_channels(c, o); return 0; }
    pose a;
    if (!aos_pose(c->r, &a)) return PP_NO_MEM;
    for (uint32_t j = 0; j < c->r->N; j++) { a.j[j] = s_idj; a.jw[j] = 0; }
    to_aos(c, o, &a);
    const int no2 = touch_aos(c, &a, n->mirror, n->swaps, n->ntouch, n->touch);
    if (!no2) from_aos(c, &a, o);
    return no2;
}
/* a layer may only be left out where the pose under it has something to say for every joint and channel the layer (its clip b;
 * NULL: not one clip) speaks for: those would come from the layer whole */
static int speaks(const ctx* c, const qpose* o, const pp_bake* b)
{
    if (o->full) return 1;
    const v4 z = _mm_setzero_ps(); int none = 0;
    for (uint32_t i = 0; i < c->p->ngroup; i++) {
        const uint32_t g = c->p->group[i], w = (uint32_t)_mm_movemask_ps(_mm_cmpeq_ps(_mm_loadu_ps(o->w + 4 * g), z));
        none |= (int)(w & c->p->keep[i] & (b ? (uint32_t)_mm_movemask_ps(_mm_cmpneq_ps(_mm_loadu_ps(b->w + 4 * g), z)) : 15u));
    }
    for (uint32_t i = 0; i < c->r->NU; i++) none |= o->cw[i] == 0 && (!b || b->cw[i] != 0);
    return !none;
}
/* What a layer adds, too small to see at this distance: 1. The game adds a clip's difference from its first frame as two blends,
 * (P mixed with the clip by a) mixed with the clip at 0 by -b, (1 - a)(1 + b) = 1: P + b (clip - its first frame). How far the
 * clip's frame is from its first one is in its rows' `move`. */
static const pp_bake* unseen_pair(const ctx* c, const pp_node* n)
{
    const pp_req* q = c->q;
    if (!(n->t < 0) || !(n->a & 0x4000) || (n->a & 0x3FFF) >= q->nn || !(n->b & 0x8000) || (n->b & 0x3FFF) >= q->nl) return NULL;
    const pp_node* m = &q->node[n->a & 0x3FFF];
    if (m->kind || (m->mirror | m->swaps | m->ntouch) || !(m->b & 0x8000) || (m->b & 0x3FFF) >= q->nl || !(absf((1.0f - m->t) * (1.0f - n->t) - 1.0f) < 0.02f)) return NULL;
    const pp_leaf *one = &q->leaf[m->b & 0x3FFF], *zero = &q->leaf[n->b & 0x3FFF]; clip_at k;
    if (one->clip != zero->clip || one->mirror != zero->mirror || zero->time != 0 || one->ntouch || zero->ntouch || !clip_open(c->io, one->clip, one->time, c->r, &k)) return NULL;
    const pp_bake* b = bake_find(one->clip, k.set, c->r->perm, one->mirror, &k);
    return b && -n->t * b->move[k.f] * c->px < 1.0f ? b : NULL;
}
static const pp_bake* one_clip(const ctx* c, uint32_t e)
{
    clip_at k; const uint32_t i = e & 0x3FFF;
    if (!(e & 0x8000) || i >= c->q->nl || !clip_open(c->io, c->q->leaf[i].clip, c->q->leaf[i].time, c->r, &k)) return NULL;
    return bake_find(c->q->leaf[i].clip, k.set, c->r->perm, c->q->leaf[i].mirror, &k);
}
static int node(ctx* c, uint32_t i, uint32_t d, qpose* o)
{
    const pp_node* n = &c->q->node[i]; const float T = n->t; qpose b; int no;
    const int far_ = !n->kind && c->px > 0 && c->p->lod;
    const pp_bake* add = far_ ? unseen_pair(c, n) : NULL;
    if (add) {
        const pp_node* m = &c->q->node[n->a & 0x3FFF];
        c->seen++;
        if ((no = tree(c, m->a, d, o)) || speaks(c, o, add)) return no;
        if ((no = tree(c, m->b, d + 1, &b))) return no;              /* some joints have only the layer's word */
        mix_poses(c, o, &b, m->t);
        if ((no = tree(c, n->b, d + 1, &b))) return no;
        mix_poses(c, o, &b, T);
        return 0;
    }
    if (T == 1.0f && !n->kind) {                                     /* all of the right one, if it speaks for every joint: the left is not looked at */
        if ((no = tree(c, n->b, d, o)) || o->full) return no;
        if ((no = tree(c, n->a, d + 1, &b))) return no;
        mix_poses(c, &b, o, T);
        const room r = t_slot[d]; t_slot[d] = t_slot[d + 1]; t_slot[d + 1] = r;
        *o = b;
        return 0;
    }
    if ((no = tree(c, n->a, d, o)) || (T == 0 && !n->kind && o->full)) return no;
    if (far_ && absf(T) * 80.0f * c->px < 1.0f && speaks(c, o, one_clip(c, n->b))) return 0;  /* (80 cm: two poses are hardly farther apart) */
    if ((no = tree(c, n->b, d + 1, &b))) return no;
    if (n->kind) return layer_poses(c, o, &b, T, n->kind);
    mix_poses(c, o, &b, T);
    return 0;
}

/* ---- the program ---- */
/* children under their parents (job218_ops.h op 3), four at a time over the plan's lists */
static void fk_down(jnt* lp, jnt* mp, const pp_fk* f, uint32_t n)
{
    for (; n--; f++) {
        const jnt *c[4], *pm[4]; jnt* o[4]; v4 q[4], t[4], s[4], Q[4], T[4], S[4], r[4], x[3];
        for (int k = 0; k < 4; k++) { c[k] = &lp[f->c[k]]; o[k] = &mp[f->c[k]]; pm[k] = f->top >> k & 1 ? &s_idj : &mp[f->p[k]]; }
        get4(c, 0, q); get4(c, 1, t); get4(c, 2, s); get4(pm, 0, Q); get4(pm, 1, T); get4(pm, 2, S);
        for (int k = 0; k < 3; k++) { x[k] = mul4(t[k], S[k]); s[k] = mul4(s[k], S[k]); }
        if (f->own) {
            v4 w[4]; for (int k = 0; k < 4; k++) w[k] = f->own >> k & 1 ? lp[f->p[k]].s : F1(1);
            _MM_TRANSPOSE4_PS(w[0], w[1], w[2], w[3]); for (int k = 0; k < 3; k++) s[k] = mul4(s[k], rcp4(w[k]));
        }
        s[3] = F1(1);
        qmul_4(Q, q, r); unit4(r); qrot_4(Q, x, t);
        for (int k = 0; k < 3; k++) t[k] = add4(t[k], T[k]);
        t[3] = F1(1);
        put4(o, r, t, s);
    }
}
/* and back (op 4) */
static void fk_up(jnt* lp, const jnt* mp, const pp_fk* f, uint32_t n)
{
    for (; n--; f++) {
        const jnt *m[4], *pm[4]; jnt* o[4]; v4 own[4], q[4], t[4], s[4], Q[4], T[4], S[4], r[4], d[3];
        for (int k = 0; k < 4; k++) { m[k] = &mp[f->c[k]]; o[k] = &lp[f->c[k]]; pm[k] = f->top >> k & 1 ? &s_idj : &mp[f->p[k]]; own[k] = f->own >> k & 1 ? lp[f->p[k]].s : F1(1); }
        get4(m, 0, q); get4(m, 1, t); get4(m, 2, s); get4(pm, 0, Q); get4(pm, 1, T); get4(pm, 2, S);
        _MM_TRANSPOSE4_PS(own[0], own[1], own[2], own[3]);
        for (int k = 0; k < 3; k++) { Q[k] = neg4(Q[k]); S[k] = rcp4(S[k]); d[k] = sub4(t[k], T[k]); s[k] = mul4(mul4(s[k], own[k]), S[k]); }
        qmul_4(Q, q, r); qrot_4(Q, d, t);
        for (int k = 0; k < 3; k++) t[k] = mul4(t[k], S[k]);
        t[3] = s[3] = F1(1);
        put4(o, r, t, s);
    }
}

/* a hanging chain nobody can tell from a stiff one: its state goes with the pose, at rest, so it hangs right when seen again */
static void chain_rest(anim* a)
{
    const uint8_t* h = data1(a, 8);
    if (!h) return;
    const uint32_t n = RU(h), at = RU(h + 2);
    data1(a, 56); data1(a, 80 * (size_t)(n ? n : 1)); data1(a, 16 + 32 * (size_t)n); uint8_t* st = data2(a, 16 + 32 * (size_t)n);
    if (a->bad || at + 28 * (size_t)(n ? n : 1) > (size_t)(a->b1_end - h)) { a->bad = 1; return; }
    const uint8_t* links = h + at;
    WV(st, one3(mpoint(&a->root, MP(a, RH(links + 24))->t)));
    for (uint32_t i = 0; i < n; i++) { WV(st + 16 + 32 * i, one3(mpoint(&a->root, MP(a, RH(links + 28 * i + (i + 1 < n ? 52 : 24)))->t))); WV(st + 32 + 32 * i, _mm_setzero_ps()); }
}

/* ---- the matrices ---- */
SI v4 clean4(v4 x) { x = _mm_and_ps(x, _mm_cmpord_ps(x, x)); return _mm_min_ps(_mm_max_ps(x, F1(-3.4028235e38f)), F1(3.4028235e38f)); }
/* the kept joints of `mp` through the root into the world, and the skinning palette; the ones left out as their kept parent has
 * it. world, pal: big-endian, by joint */
static void matrices_out(const pp_rig* r, const pp_plan* p, const jnt* mp, const mat* root, uint8_t* world, uint8_t* pal, v4 (*S)[3])
{
    v4 R[4][3]; const v4 one = F1(1);
    for (int i = 0; i < 4; i++) for (int k = 0; k < 3; k++) R[i][k] = F1(((const float*)&root->r[i])[k]);
    for (uint32_t gi = 0; gi < p->ngroup; gi++) {
        const uint32_t g = p->group[gi], keep = p->keep[gi]; const jnt* J[4] = { &mp[4 * g], &mp[4 * g + 1], &mp[4 * g + 2], &mp[4 * g + 3] };
        v4 q[4], t[4], s[4], L[3][3], M[4][3];
        get4(J, 0, q); get4(J, 1, t); get4(J, 2, s);
        const v4 x2 = add4(q[0], q[0]), y2 = add4(q[1], q[1]), z2 = add4(q[2], q[2]), xx = mul4(q[0], x2), yy = mul4(q[1], y2), xw = mul4(q[3], x2), yw = mul4(q[3], y2), zw = mul4(q[3], z2), oz = nmad(q[2], z2, one);
        L[0][0] = mul4(sub4(oz, yy), s[0]); L[0][1] = mul4(mad(q[0], y2, zw), s[0]); L[0][2] = mul4(sub4(mul4(q[0], z2), yw), s[0]);
        L[1][0] = mul4(sub4(mul4(q[0], y2), zw), s[1]); L[1][1] = mul4(sub4(oz, xx), s[1]); L[1][2] = mul4(mad(q[1], z2, xw), s[1]);
        L[2][0] = mul4(mad(q[0], z2, yw), s[2]); L[2][1] = mul4(sub4(mul4(q[1], z2), xw), s[2]); L[2][2] = mul4(sub4(sub4(one, yy), xx), s[2]);
        for (int k = 0; k < 3; k++) {
            for (int a = 0; a < 3; a++) M[a][k] = mad(L[a][2], R[2][k], mad(L[a][1], R[1][k], mul4(L[a][0], R[0][k])));
            M[3][k] = add4(mad(t[2], R[2][k], mad(t[1], R[1][k], mul4(t[0], R[0][k]))), R[3][k]);
        }
        v4 W4[4][4];
        for (int a = 0; a < 4; a++) {
            for (int k = 0; k < 3; k++) W4[a][k] = clean4(M[a][k]);
            W4[a][3] = a == 3 ? one : _mm_setzero_ps();
            _MM_TRANSPOSE4_PS(W4[a][0], W4[a][1], W4[a][2], W4[a][3]);
        }
        for (uint32_t i = 0; i < 4; i++) {
            if (!(keep >> i & 1)) continue;
            const uint32_t sl = 4 * g + i, j = r->joint[sl]; const v4* I = r->ib[sl]; v4* P = S[sl];
            for (int a = 0; a < 4; a++) WV(world + 64 * j + 16 * a, W4[a][i]);
            /* the palette: over a point of the rest pose, row k = this joint's columns over the inverse rest matrix's rows */
            v4 c0 = W4[0][i], c1 = W4[1][i], c2 = W4[2][i], c3 = W4[3][i];
            _MM_TRANSPOSE4_PS(c0, c1, c2, c3);
            const v4 col[3] = { c0, c1, c2 };
            for (int k = 0; k < 3; k++) {
                P[k] = clean4(add4(mad(SPL(col[k], 2), I[2], mad(SPL(col[k], 1), I[1], mul4(SPL(col[k], 0), I[0]))), _mm_blend_ps(_mm_setzero_ps(), col[k], 8)));
                WV(pal + 48 * j + 16 * k, P[k]);
            }
        }
    }
    v4 rootP[3] = { root->r[0], root->r[1], root->r[2] }; { v4 w = root->r[3]; _MM_TRANSPOSE4_PS(rootP[0], rootP[1], rootP[2], w); (void)w; }
    for (uint32_t i = 0; i < p->ndrop; i++) {
        const pp_drop* d = &p->drop[i]; const v4* P = d->up == 0xFFFF ? rootP : S[d->up]; const mat* B = &r->bind[d->slot];
        v4 c0 = P[0], c1 = P[1], c2 = P[2], c3 = IDQ;
        for (int k = 0; k < 3; k++) WV(pal + 48 * d->joint + 16 * k, P[k]);
        _MM_TRANSPOSE4_PS(c0, c1, c2, c3);
        for (int a = 0; a < 4; a++) { const v4 b = B->r[a]; WV(world + 64 * d->joint + 16 * a, clean4(mad(SPL(b, 3), c3, mad(SPL(b, 2), c2, mad(SPL(b, 1), c1, mul4(SPL(b, 0), c0)))))); }
    }
}

/* ---- rigs and plans: found, or made and kept ---- */
#define RIG_SLOTS 1024u
static pp_rig* volatile s_rig[RIG_SLOTS]; static pp_rig* s_oldrig[256]; static uint32_t s_noldrig; static volatile uint32_t s_rig_lock;
static pp_rig* rig_of(const pp_io* io, uint32_t ea, uint32_t size, int* why)
{
    const uint8_t* g = io->read(io->me, ea, size);
    if (!g) { *why = PP_NO_ADDR; return NULL; }
    const uint32_t h = mix32(ea * 0x9E3779B1u, 7), sign = sign_of(g, size); uint32_t at = 0; int found = 0;
    for (uint32_t i = 0; i < 32; i++) {
        pp_rig* r = __atomic_load_n(&s_rig[(h + i) & (RIG_SLOTS - 1)], __ATOMIC_ACQUIRE);
        if (r && r->ea == ea && r->size == size && r->sign == sign) { if (r->used != s_frame) r->used = s_frame; return r; }
    }
    lock_take(&s_rig_lock);
    for (uint32_t i = 0; i < 32; i++) {                              /* (another thread may just have made it) */
        const uint32_t s = (h + i) & (RIG_SLOTS - 1); pp_rig* r = s_rig[s];
        if (r && r->ea == ea) { if (r->size == size && r->sign == sign) { lock_give(&s_rig_lock); return r; } at = s; found = 2; }
        if (!r && !found) { at = s; found = 1; }
    }
    if (!found) {                                                    /* 32 others: the one not posed for the longest time goes (loads leave theirs behind) */
        at = h & (RIG_SLOTS - 1);
        for (uint32_t i = 1; i < 32; i++) { const uint32_t s = (h + i) & (RIG_SLOTS - 1); if (s_frame - s_rig[s]->used > s_frame - s_rig[at]->used) at = s; }
    }
    pp_rig* r = rig_make(io, ea, size, why);
    if (r) {
        r->used = s_frame;
        PP_COUNT(rigs, 1);
        if (s_rig[at] && s_noldrig < 256) s_oldrig[s_noldrig++] = s_rig[at];      /* (more than 256 between two frames: a leak of a few KB) */
        __atomic_store_n(&s_rig[at], r, __ATOMIC_RELEASE);
    }
    lock_give(&s_rig_lock);
    return r;
}
#define PLANS_MOST 512u
static const pp_plan* plan_of(pp_rig* r, uint32_t lod, uint64_t want, const uint64_t* need, const uint64_t* also)
{
    uint64_t h = lod * 0x9E3779B97F4A7C15ull ^ want, own[PP_MAX_JOINTS / 64], every[PP_MAX_JOINTS / 64];
    for (uint32_t w = 0; w < PP_MAX_JOINTS / 64; w++) own[w] = lod ? also[w] & ~need[w] : 0;       /* (near: all of them stay anyway) */
    for (uint32_t w = 0; w < PP_MAX_JOINTS / 64; w++) { h = (h ^ need[w]) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; h = (h ^ own[w]) * 0xC2B2AE3D27D4EB4Full; h ^= h >> 31; }
    for (int turn = 0;; turn++) {
        for (pp_plan* p = __atomic_load_n(&r->plans, __ATOMIC_ACQUIRE); p; p = p->next)
            if (p->hash == h && p->lod == lod && p->want == want && !memcmp(p->need, need, sizeof own) && !memcmp(p->keep_, own, sizeof own)) { if (turn) lock_give(&s_rig_lock); return p; }
        if (turn) break;
        lock_take(&s_rig_lock);
    }
    pp_plan* p = NULL;
    if (r->nplans < PLANS_MOST || (!lod && !~want)) {
        if ((p = plan_make(r, lod, want, need, own))) { PP_COUNT(plans, 1); p->hash = h; r->nplans++; p->next = r->plans; __atomic_store_n(&r->plans, p, __ATOMIC_RELEASE); }
        lock_give(&s_rig_lock);
        return p;
    }
    lock_give(&s_rig_lock);                                          /* a rig with very many sets: the plan for all joints and all steps */
    static volatile uint32_t said;
    if (!said && !__atomic_exchange_n(&said, 1u, __ATOMIC_RELAXED)) fprintf(stderr, "[pose-host] rig 0x%08X has %u plans: other poses of it work out every joint from here on\n", r->ea, PLANS_MOST);
    memset(every, 0, sizeof every);
    for (uint32_t j = 0; j < r->tot; j++) NEED(every, j);
    return plan_of(r, 0, ~0ull, every, every);
}

/* ---- far people at the same moment of the same clips: the model pose made once ---- */
#define SHARE_SLOTS 256u
typedef struct { volatile uint32_t lock; uint32_t frame, room; uint64_t key; const pp_plan* plan; float* ch; jnt* mp; } share;
static share s_share[SHARE_SLOTS];
SI uint64_t mix64(uint64_t h, uint64_t v) { h = (h ^ v) * 0x9E3779B97F4A7C15ull; return h ^ h >> 29; }
/* the clips' times (quarters of a frame, the farthest whole ones) and the weights rounded to what cannot be seen; so that two that round alike get the very same pose the request
 * itself is rounded */
static uint64_t share_key(ctx* c, uint32_t data_n)
{
    pp_req* q = c->q; uint64_t h = (uint64_t)(uintptr_t)c->p;
    for (uint32_t i = 0; i < q->nl; i++) {
        pp_leaf* l = &q->leaf[i]; clip_at k;
        if (l->ntouch || !clip_open(c->io, l->clip, l->time, c->r, &k)) return 0;
        const uint32_t per = c->whole ? 1 : 4, f = per * (k.first + k.f) + (uint32_t)(k.frac * (float)per + 0.5f); const float fps = RF(k.H + 8);
        if (fps > 0) l->time = ((float)f / (float)per + 0.001f) / fps;
        h = mix64(h, (uint64_t)l->clip << 32 | f << 2 | l->mirror | l->swaps << 1);
    }
    for (uint32_t i = 0; i < q->nn; i++) {
        pp_node* n = &q->node[i];
        if (n->ntouch || !(absf(n->t) < 1000.0f)) return 0;
        if (n->t > 0 && n->t < 1) n->t = (float)(int)(n->t * 32.0f + 0.5f) * (1.0f / 32.0f);
        uint32_t t; memcpy(&t, &n->t, 4);
        h = mix64(mix64(h, (uint64_t)t << 32 | n->kind << 2 | n->mirror | n->swaps << 1), (uint64_t)n->a << 16 | n->b);
    }
    for (uint32_t i = 0; i + 8 <= data_n; i += 8) { uint64_t v; memcpy(&v, q->data + i, 8); h = mix64(h, v); }
    return h ? h : 1;
}
static int share_take(const ctx* c, uint64_t key, jnt* mp, float* ch)
{
    share* s = &s_share[(key >> 32 ^ key) & (SHARE_SLOTS - 1)]; int got = 0;
    if (__atomic_exchange_n(&s->lock, 1u, __ATOMIC_ACQUIRE)) return 0;
    if (s->key == key && s->plan == c->p && s->mp) {
        for (uint32_t i = 0; i < c->p->ngroup; i++) memcpy(&mp[4 * c->p->group[i]], &s->mp[4 * i], 4 * sizeof(jnt));
        memcpy(ch, s->ch, 4 * c->r->NU); s->frame = s_frame; got = 1;
    }
    lock_give(&s->lock);
    return got;
}
static void share_put(const ctx* c, uint64_t key, const jnt* mp, const float* ch)
{
    share* s = &s_share[(key >> 32 ^ key) & (SHARE_SLOTS - 1)]; const uint32_t n = 4 * c->p->ngroup, room_ = (uint32_t)sizeof(jnt) * n + 4 * c->r->NU + 16;
    if (__atomic_exchange_n(&s->lock, 1u, __ATOMIC_ACQUIRE)) return;
    if (s->room < room_) { pp_free(s->mp); s->mp = pp_alloc(room_); s->room = s->mp ? room_ : 0; }
    if (s->mp) {
        s->ch = (float*)(s->mp + n); s->key = key; s->plan = c->p; s->frame = s_frame;
        for (uint32_t i = 0; i < c->p->ngroup; i++) memcpy(&s->mp[4 * i], &mp[4 * c->p->group[i]], 4 * sizeof(jnt));
        memcpy(s->ch, ch, 4 * c->r->NU);
    }
    lock_give(&s->lock);
}

/* ---- the whole ---- */
static void put_all(const pp_io* io, uint32_t ea, const uint8_t* p, uint32_t n)
{
    for (; n > 0x4000; ea += 0x4000, p += 0x4000, n -= 0x4000) io->write(io->me, ea, p, 0x4000);
    if (n) io->write(io->me, ea, p, n);
}
static mat load_mat(const float* f) { mat m; for (int i = 0; i < 4; i++) m.r[i] = _mm_loadu_ps(f + 4 * i); return m; }
/* its last matrices moved with it */
static int rigid(const pp_req* q, const pp_io* io, uint32_t N)
{
    const mat a = load_mat(q->old_root), b = load_mat(q->root); mat ai = minv(&a), D = mmul(&ai, &b);
    for (int i = 0; i < 4; i++) if (bad3(D.r[i])) return PP_NO_RIG;
    const uint8_t *w = io->read(io->me, q->bones, 64 * N), *p = q->palette ? io->read(io->me, q->palette, 48 * N) : NULL;
    uint8_t* out = room_for(&t_out, 112 * (size_t)(N + 8));
    if (!w) return PP_NO_ADDR;
    if (!out) return PP_NO_MEM;
    v4 C[3] = { D.r[0], D.r[1], D.r[2] }, C3 = D.r[3]; _MM_TRANSPOSE4_PS(C[0], C[1], C[2], C3);       /* the columns */
    for (uint32_t j = 0; j < N; j++) {
        for (int k = 0; k < 4; k++) { const v4 r = RV(w + 64 * j + 16 * k); WV(out + 64 * j + 16 * k, clean4(k == 3 ? withw(mpoint(&D, r), F1(1)) : xyz0(mdir(&D, r)))); }
        if (!p) continue;
        const v4 x = RV(p + 48 * j), y = RV(p + 48 * j + 16), z = RV(p + 48 * j + 32);
        for (int k = 0; k < 3; k++) WV(out + 64 * N + 48 * j + 16 * k, clean4(add4(mad(SPL(C[k], 2), z, mad(SPL(C[k], 1), y, mul4(SPL(C[k], 0), x))), _mm_blend_ps(_mm_setzero_ps(), C[k], 8))));
    }
    put_all(io, q->bones, out, 64 * N);
    if (p) put_all(io, q->palette, out + 64 * N, 48 * N);
    PP_COUNT(rigid, 1);
    return 0;
}

static int run(pp_req* q, const pp_io* io)
{
    int why = PP_OK;
    pp_rig* r = rig_of(io, q->rig, q->rig_size, &why);
    if (!r) return why;
    if ((q->bones | q->palette | q->chans) & 15) return PP_NO_ADDR;
    if (q->rigid) return rigid(q, io, r->N);
    if (!q->nl || q->nl > PP_MAX_LEAVES || q->nn != q->nl - 1) return PP_NO_TREE;
    const uint32_t tot = r->tot, N = r->N, NU = r->NU, all = r->spare + 1;

    /* the values for the program's steps, and what they hand back (it starts as the game's memory holds it) */
    uint32_t back = 0, nout = 0;
    for (uint32_t k = 0; k < q->nback; k++) { const uint32_t n = q->back[k].size; if ((q->back[k].ea & 15) || (n > 15 && n & 15) || n > 0x8000) return PP_NO_ADDR; back += (n + 15) & ~15u; }
    if (back > 0x10000 || q->back_size > 0x10000) return PP_NO_ADDR;
    if (back < q->back_size) back = (q->back_size + 15) & ~15u;
    back += 256;                                                     /* (a step asks for the room of five records where the game keeps four) */
    uint8_t* work = room_for(&t_work, sizeof(jnt) * 2 * all + 48 * (size_t)all + 4 * (NU + 8) + back + 256);
    uint8_t* out = room_for(&t_out, 112 * (size_t)(N + 8));
    if (!work || !out) return PP_NO_MEM;
    jnt *lp = (jnt*)work, *mp = lp + all; v4 (*S)[3] = (v4 (*)[3])(mp + all); float* ch = (float*)(S + all); uint8_t* vals = (uint8_t*)(ch + ((NU + 8) & ~3u));
    for (uint32_t k = 0; k < q->nback; k++) {
        const uint32_t n = q->back[k].size;
        if (n) { const uint8_t* s = io->read(io->me, q->back[k].ea, n); if (!s) return PP_NO_ADDR; memcpy(vals + nout, s, n); }
        nout += (n + 15) & ~15u;
    }
    if (nout < back) { memset(vals + nout, 0, back - nout); nout = back; }
    anim A = { .lp = lp, .mp = mp, .ch = ch, .nch = NU, .tot = tot, .N = N, .par = r->par, .comp = r->comp, .refi = r->refi, .refq = r->refq, .pairs = r->bytes,
               .root = load_mat(q->root), .now = q->now, .sp = q->cursor_size ? q->data + q->cursor : NULL, .b1 = q->data + q->values, .b2 = vals, .count = 0xFFFFFFFF,
               .rig_end = r->end, .b1_end = q->data + q->data_size, .b2_end = vals + nout, .slot = r->slot };
    for (int i = 0; i < 4; i++) { if (bad3(A.root.r[i])) return PP_NO_ADDR; A.root.r[i] = withw(A.root.r[i], i == 3 ? F1(1) : _mm_setzero_ps()); }
    const mat root = A.root;

    /* the level of detail: the farthest one whose missing joints move less than about one and a half dots (they turn by 40 degrees
     * or so against their parent: 0.7 of their reach) */
    uint32_t lod = 0;
    ctx c = { .q = q, .io = io, .r = r, .px = q->px_per_cm > 0 && q->px_per_cm < 1e6f ? q->px_per_cm : 0 };
    if (g_pp_lod && c.px > 0 && N >= 48) while (lod + 1 < PP_LODS && s_class_reach[lod_class(lod + 1) + 1] * 0.7f * c.px < 1.5f) lod++;
    c.straight = lod >= 2; c.whole = lod >= 4;
    uint64_t need[PP_MAX_JOINTS / 64] = { 0 }, also[PP_MAX_JOINTS / 64] = { 0 }, want = 0; uint8_t* at[PP_MAX_STEPS] = { 0 };
    { anim B = A; if (!steps_wanted(r, &B, need, &want, at)) return PP_NO_STEP; }
    for (uint32_t i = 0; i < q->npin; i++) if (q->pin[i] < tot) NEED(also, q->pin[i]);
    int turns = 0;
again:
    if (lod) for (uint32_t w = 0; w < PP_MAX_JOINTS / 64; w++) also[w] |= c.roams[w] = __atomic_load_n(&r->roams[w], __ATOMIC_RELAXED);
    c.seen = c.leaves = 0;
    const pp_plan* p = c.p = plan_of(r, lod, want, need, also);
    if (!p) return PP_NO_MEM;
    memset(mp, 0, sizeof(jnt) * all);

    uint64_t key = 0; uint32_t free_ops = 1;
    if (lod >= 2 && g_pp_share && !q->nback) {
        for (uint32_t i = 0; i < r->nstep; i++) if (r->step[i].want >= 0 && want >> r->step[i].want & 1 && r->step[i].op != 9 && r->step[i].op != 12 && r->step[i].op != 15 && r->step[i].op != 16) free_ops = 0;
        if (free_ops) key = share_key(&c, q->cursor_size ? q->data_size : 0);
    }
    if (key && share_take(&c, key, mp, ch)) PP_COUNT(shared, 1);
    else {
        qpose o;
        const int no = tree(&c, q->nn ? 0x4000u | (q->nn - 1u) : 0x8000u, 0, &o);
        if (no == PP_AGAIN && turns++ < 8) goto again;
        if (no) return no == PP_AGAIN ? PP_NO_TREE : no;
        for (uint32_t i = 0; i < p->ngroup; i++) {                   /* a joint after the other from here on */
            const uint32_t g = p->group[i]; quad z = o.g[g]; v4 t3 = F1(1), s3 = F1(1); jnt* J = &lp[4 * g];
            _MM_TRANSPOSE4_PS(z.q[0], z.q[1], z.q[2], z.q[3]); _MM_TRANSPOSE4_PS(z.t[0], z.t[1], z.t[2], t3); _MM_TRANSPOSE4_PS(z.s[0], z.s[1], z.s[2], s3);
            for (int k = 0; k < 4; k++) J[k].q = z.q[k];
            J[0].t = z.t[0]; J[1].t = z.t[1]; J[2].t = z.t[2]; J[3].t = t3; J[0].s = z.s[0]; J[1].s = z.s[1]; J[2].s = z.s[2]; J[3].s = s3;
        }
        memcpy(&lp[4 * r->G], r->more, sizeof(jnt) * (tot - N)); lp[r->spare] = s_idj;
        memcpy(ch, o.ch, 4 * NU); ch[NU] = 0;
        PP_COUNT(leaves, c.leaves); PP_COUNT(leaves_all, q->nl);
        for (uint32_t i = 0; i < p->nstep; i++) {
            const pp_pstep* s = &p->step[i];
            if (s->op == 3) { fk_down(lp, mp, s->fk, s->n); continue; }
            if (s->op == 4) { fk_up(lp, mp, s->fk, s->n); continue; }
            if (s->op >= 9) {
                if (!at[s->count]) continue;                         /* (the plan for all steps: this character has no values for this one) */
                A.sp = at[s->count]; A.count = RU(A.sp) - 1u;
                if (s->op == 14 && lod >= 2) { A.sp += 2; chain_rest(&A); if (A.bad) return PP_NO_STEP; continue; }
            }
            s_ops[s->op](&A, s->at);
            if (A.bad) return PP_NO_STEP;
        }
        PP_COUNT(steps, p->nstep);
        if (key) share_put(&c, key, mp, ch);
    }

    /* out: nothing can fail from here on */
    matrices_out(r, p, mp, &root, out, out + 64 * N, S);
    if (q->palette) put_all(io, q->palette, out + 64 * N, 48 * N);
    if (q->chans && NU) {
        const uint32_t n = (4 * NU + 15) & ~15u; uint8_t rec[0x1010];
        const uint8_t* was = io->read(io->me, q->chans, n);          /* the places past the last channel keep what is there */
        if (was) memcpy(rec, was, n); else memset(rec, 0, n);
        for (uint32_t i = 0; i < NU; i++) { const float f = ch[i] == ch[i] ? ch[i] : 0; uint32_t v; memcpy(&v, &f, 4); WW(rec + 4 * i, v); }
        io->write(io->me, q->chans, rec, n);
    }
    for (uint32_t k = 0, o = 0; k < q->nback; k++) { const uint32_t n = q->back[k].size; put_all(io, q->back[k].ea, vals + o, n); o += (n + 15) & ~15u; }
    put_all(io, q->bones, out, 64 * N);
    PP_COUNT(poses, 1); PP_COUNT(joints, p->nkept); PP_COUNT(joints_all, N); PP_COUNT(lod[lod], 1);
    return PP_OK;
}
static int eval(pp_req* q, const pp_io* io)
{
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(PP_CSR);
    const int no = run(q, io);
    _mm_setcsr(csr);
    if (no) PP_COUNT(declined, 1);
    return no;
}

/* between two frames, when nothing here runs: the replaced ones are freed, the longest unused unpacked clips leave a full room */
static void quiet(uint32_t frame, uint64_t budget)
{
    __atomic_store_n(&s_frame, frame, __ATOMIC_RELEASE);
    for (; s_nold; s_nold--) bake_free(s_old[s_nold - 1]);
    if (s_noldrig) {
        s_ask_out = s_ask_in;                                        /* the questions name rigs; the poses ask again */
        for (uint32_t i = 0; i < SHARE_SLOTS; i++) s_share[i].plan = NULL;
        for (; s_noldrig; s_noldrig--) rig_free(s_oldrig[s_noldrig - 1]);
    }
    if (s_bake_bytes <= budget) return;
    static uint32_t hand;                                            /* the oldest first: a look round the table for each age, a part of it a frame */
    for (uint32_t age = 1u << 12; s_bake_bytes > budget && age; age >>= 2)
        for (uint32_t i = 0; i < BAKE_SLOTS && s_bake_bytes > budget; i++) {
            const uint32_t at = (hand + i) & (BAKE_SLOTS - 1); pp_bake* b = s_bake[at];
            if (!b || frame - b->used < age) continue;
            s_bake[at] = NULL; s_bake_bytes -= b->bytes; bake_free(b); PP_COUNT(evicted, 1);
            hand = at + 1;
        }
}

const pp_api PP_API = { eval, bake_one, quiet };
#if defined(PP_PUSHED)
#pragma clang attribute pop
#endif
