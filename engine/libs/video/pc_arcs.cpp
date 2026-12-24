/* pc_arcs.cpp -- the arcs' records on their way from the game's thread to the draw thread, and the CPU's evaluator:
 * pc_arc_eval.h and pc_trail_eval.h compiled as C++ on SSE4.1 vectors (pc_arcs.h). */
#include "pc_arcs.h"
#include <smmintrin.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- GLSL's types and functions, as far as pc_arc_eval.h uses them ---- */
namespace {
typedef uint32_t uint;
struct vec3 {
    union { __m128 m; struct { float x, y, z, pad; }; };
    vec3() : m(_mm_setzero_ps()) {}
    vec3(__m128 v) : m(v) {}
    vec3(float a, float b, float c) : m(_mm_setr_ps(a, b, c, 0.0f)) {}
};
struct vec4 {
    union { __m128 m; struct { float x, y, z, w; }; float f[4]; };
    vec4() : m(_mm_setzero_ps()) {}
    vec4(__m128 v) : m(v) {}
    vec4(float a, float b, float c, float d) : m(_mm_setr_ps(a, b, c, d)) {}
    float operator[](uint i) const { return f[i & 3u]; }
};
inline vec3 operator+(vec3 a, vec3 b) { return _mm_add_ps(a.m, b.m); }
inline vec3 operator-(vec3 a, vec3 b) { return _mm_sub_ps(a.m, b.m); }
inline vec3 operator*(vec3 a, float s) { return _mm_mul_ps(a.m, _mm_set1_ps(s)); }
inline vec4 operator+(vec4 a, vec4 b) { return _mm_add_ps(a.m, b.m); }
inline vec4 operator-(vec4 a, vec4 b) { return _mm_sub_ps(a.m, b.m); }
inline vec4 operator*(vec4 a, float s) { return _mm_mul_ps(a.m, _mm_set1_ps(s)); }
inline float dot(vec3 a, vec3 b) { return _mm_cvtss_f32(_mm_dp_ps(a.m, b.m, 0x71)); }
inline vec3 cross(vec3 a, vec3 b)
{
    const __m128 r = _mm_sub_ps(_mm_mul_ps(a.m, _mm_shuffle_ps(b.m, b.m, 0xC9)), _mm_mul_ps(b.m, _mm_shuffle_ps(a.m, a.m, 0xC9)));
    return _mm_shuffle_ps(r, r, 0xC9);
}
inline float min(float a, float b) { return b < a ? b : a; }
inline float max(float a, float b) { return a < b ? b : a; }
inline uint min(uint a, uint b) { return b < a ? b : a; }
inline uint max(uint a, uint b) { return a < b ? b : a; }
inline int min(int a, int b) { return b < a ? b : a; }
inline float inversesqrt(float x) { return 1.0f / sqrtf(x); }
inline float sqrt(float x) { return sqrtf(x); }
inline float abs(float x) { return fabsf(x); }
inline float ceil(float x) { return ceilf(x); }
inline uint floatBitsToUint(float f) { uint u; memcpy(&u, &f, 4); return u; }
inline float bits(uint u) { float f; memcpy(&f, &u, 4); return f; }

/* The zigzag of an arc is the same for its whole life: kept by its seed and the style's four numbers, so a drawn frame
 * costs the path and the ribbon only. */
struct Walk { uint seed, n; float cone, lo, span, total; vec3 pos[22]; };
enum { WALKS = 256 };

struct Eval {
    const float (*rec)[4];
    const int8_t* slot;
    uint nslots;
    float* out;                 /* the arc's first vertex, or NULL */
    float (*joint)[4];          /* (pc_arcs_shape) its joints, or NULL */
    Walk* walks;
    vec3 g_pos_own[22];
    vec3* g_pos;
    float g_tab[32];
    uint g_seen;
    vec3 g_sum, g_prev;
    float g_param;
    uint g_base;
    uint g_fade;
    const float (*fade)[4];     /* the fade picture's record */

    vec4 R(uint i) const { return _mm_loadu_ps(rec[i]); }
    vec4 F(uint i) const { return _mm_loadu_ps(fade[i + 1u]); }
    void fx_vert(uint i, vec4 pos, vec4 col, vec4 dv, vec4 corner)
    {
        float* v = out + (size_t)i * nslots * 4u;
        for (uint s = 0; s < nslots; s++) _mm_storeu_ps(v + 4u * s, _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f));
        if (slot[0] >= 0) _mm_storeu_ps(v + 4 * slot[0], pos.m);
        if (slot[1] >= 0) _mm_storeu_ps(v + 4 * slot[1], col.m);
        if (slot[2] >= 0) _mm_storeu_ps(v + 4 * slot[2], dv.m);
        if (slot[3] >= 0) _mm_storeu_ps(v + 4 * slot[3], corner.m);
    }

#define PC_ARC_SRC(...) __VA_ARGS__
#include "pc_arc_eval.h"
#include "pc_trail_eval.h"
#undef PC_ARC_SRC

    float arc_walk_make(uint seed, uint n, bool whole, float cone, float lo, float span)
    {
        arc_walk_start();
        g_pos[0] = g_sum;
        for (uint i = 0; i < n; i++) { arc_walk_step(seed, n, whole, cone, lo, span, i); g_pos[i + 1u] = g_sum; }
        return g_sum.x;
    }
    vec3 arc_joint(uint, uint, bool, float, float, float, uint i) const { return g_pos[i]; }
    float arc_path(vec3 p0, vec3 span, vec3 d0, vec3 d1)
    {
        vec3 last = p0;
        float s = 0.0f;
        g_tab[0] = 0.0f; g_seen = 0;
        for (uint i = 1u; i < 32u; i++) {
            const vec3 q = arc_along(p0, span, d0, d1, float(i) * (1.0f / 31.0f)), e = q - last;
            s += sqrt(max(dot(e, e), 0.0f));
            g_tab[i] = s;
            last = q;
        }
        return s;
    }
    float arc_seek(vec3, vec3, vec3, vec3, float d)
    {
        uint k = g_seen;
        while (k > 0u && g_tab[k] > d) k--;
        while (k < 30u && d > g_tab[k + 1u]) k++;
        g_seen = k;
        return (arc_inv(g_tab[k + 1u] - g_tab[k]) * (d - g_tab[k]) + float(k)) * (1.0f / 31.0f);
    }
    float arc_walk(uint seed, uint n, bool whole, float cone, float lo, float span)
    {
        if (!walks) { g_pos = g_pos_own; return arc_walk_make(seed, n, whole, cone, lo, span); }
        const uint key = n | (whole ? 256u : 0u);
        Walk* w = &walks[arc_hash(seed, key) & (WALKS - 1u)];
        g_pos = w->pos;
        if (w->seed != seed || w->n != key || w->cone != cone || w->lo != lo || w->span != span) {
            w->total = arc_walk_make(seed, n, whole, cone, lo, span);
            w->seed = seed; w->n = key; w->cone = cone; w->lo = lo; w->span = span;
        }
        return w->total;
    }
    void arc_put(uint i, vec4 pos, vec4 dv, vec4 col)
    {
        if (joint) _mm_storeu_ps(joint[i], pos.m);
        if (!out) return;
        const vec4 k = R(g_base + 5u);
        float* v = out + (size_t)i * 2u * nslots * 4u;
        for (uint c = 0; c < 2u; c++, v += nslots * 4u) {
            for (uint s = 0; s < nslots; s++) _mm_storeu_ps(v + 4u * s, _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f));
            if (slot[0] >= 0) _mm_storeu_ps(v + 4 * slot[0], pos.m);
            if (slot[1] >= 0) _mm_storeu_ps(v + 4 * slot[1], col.m);
            if (slot[2] >= 0) _mm_storeu_ps(v + 4 * slot[2], dv.m);
            if (slot[3] >= 0) v[4 * slot[3]] = c ? k.y : k.x;
        }
    }
};
thread_local Walk* t_walks;
Walk* walks_get()
{
    if (!t_walks) {
        t_walks = (Walk*)_mm_malloc(sizeof(Walk) * WALKS, 16);
        if (t_walks) memset((void*)t_walks, 0, sizeof(Walk) * WALKS);      /* n = 0: no arc */
    }
    return t_walks;
}
/* the record's shape is what the header row says, and every parent is inside it */
bool rec_ok(const float (*rec)[4], uint nrows, uint* n, uint* nw, uint* nb)
{
    if (!rec || nrows < PC_ARC_HEAD) return false;
    *n = floatBitsToUint(rec[0][0]); *nw = floatBitsToUint(rec[0][1]); *nb = floatBitsToUint(rec[0][2]);
    if (*n > PC_ARC_MAX || *nw > *n || *nb > *n - *nw || PC_ARC_RECROWS(*n) > nrows) return false;
    for (uint i = 0; i < *nw + *nb; i++) {
        const uint b = floatBitsToUint(rec[PC_ARC_HEAD + PC_ARC_ROWS * i + 1u][3]);
        const bool whole = (b & 256u) != 0;
        if (whole != (i < *nw) || (b & 255u) != (whole ? PC_ARC_SEGS : PC_ARC_BSEGS)) return false;
        if (!whole && (b >> 20) >= *n) return false;
    }
    return true;
}
/* what a record is and its counts, 0 = not a sound one */
int rec_kind(const float (*rec)[4], uint nrows, uint* a, uint* b)
{
    if (!rec || nrows < 1u) return 0;
    const uint w = floatBitsToUint(rec[0][0]), n = w & 0xFFFFFFu;
    if (!(w >> 24)) { uint all; return rec_ok(rec, nrows, &all, a, b) ? PC_REC_ARCS : 0; }
    *a = n; *b = floatBitsToUint(rec[0][1]);
    switch (w >> 24) {
    case PC_REC_STREAKS: return n <= PC_PIECE_MAX && nrows >= PC_STREAK_HEAD + PC_STREAK_ROWS * n ? PC_REC_STREAKS : 0;
    case PC_REC_TRAILS:
        return n <= PC_PIECE_MAX && *b <= PC_TRAIL_STEPS && nrows >= PC_TRAIL_HEAD + PC_TRAIL_ROWS * n && ((floatBitsToUint(rec[0][3]) >> 8) & 255u) <= 56u ? PC_REC_TRAILS : 0;
    case PC_REC_FADE: return nrows >= PC_FADE_RECROWS ? PC_REC_FADE : 0;
    }
    return 0;
}
/* the words of row r that are bits, not numbers: one bit each (x = 1) */
uint rec_bits(uint kind, uint r)
{
    if (!r) return 15u;
    if (!kind) return r == 6u || r == 7u ? 15u : r >= PC_ARC_HEAD && (r - PC_ARC_HEAD) % PC_ARC_ROWS < 2u ? 8u : 0u;
    if (kind == PC_REC_FADE) return r >= 7u ? 15u : 0u;
    if (r == 1u) return 8u;
    if (kind == PC_REC_STREAKS) return r >= PC_STREAK_HEAD && (r - PC_STREAK_HEAD) % PC_STREAK_ROWS == 0u ? 8u : 0u;
    return r >= 9u && r < PC_TRAIL_HEAD ? 15u : r >= PC_TRAIL_HEAD && !((r - PC_TRAIL_HEAD) & 1u) ? 8u : 0u;
}
}   /* namespace */

uint32_t pc_rec_unit(int kind, uint32_t b) { return kind == PC_REC_STREAKS ? 4u : kind == PC_REC_TRAILS ? 2u * (b + 3u) : 0u; }
uint32_t pc_rec_verts(int kind, uint32_t a, uint32_t b) { return kind == PC_REC_ARCS ? a * PC_ARC_WVERTS + b * PC_ARC_BVERTS : a * pc_rec_unit(kind, b); }
uint32_t pc_rec_index_count(int kind, uint32_t a, uint32_t b)
{
    return kind == PC_REC_ARCS ? a * PC_ARC_WIDX + b * PC_ARC_BIDX : kind == PC_REC_STREAKS ? 6u * a : kind == PC_REC_TRAILS && a ? 6u * (a * (b + 3u) - 1u) : 0u;
}
uint32_t pc_rec_indices(int kind, uint32_t a, uint32_t b, uint32_t* out)
{
    if (kind == PC_REC_ARCS) return pc_arcs_indices(a, b, out);
    uint32_t k = 0;
    if (kind == PC_REC_STREAKS)
        for (uint32_t i = 0, v = 0; i < a; i++, v += 4u) { out[k++] = v; out[k++] = v + 1u; out[k++] = v + 2u; out[k++] = v; out[k++] = v + 2u; out[k++] = v + 3u; }
    else if (kind == PC_REC_TRAILS && a)                     /* one strip: a trail begins and ends with a point of no size */
        for (uint32_t s = 0, v = 0; s + 1u < a * (b + 3u); s++, v += 2u) { out[k++] = v; out[k++] = v + 1u; out[k++] = v + 2u; out[k++] = v + 1u; out[k++] = v + 3u; out[k++] = v + 2u; }
    return k;
}
uint32_t pc_rec_bound(float (*rows)[4], uint32_t nrows)
{
    if (!nrows) return 0;
    const uint kind = floatBitsToUint(rows[0][0]) >> 24;
    const __m128 most = _mm_set1_ps(PC_REC_LIMIT), least = _mm_set1_ps(-PC_REC_LIMIT);
    const __m128i bit = _mm_setr_epi32(1, 2, 4, 8);
    uint changed = 0;
    const uint last = kind == PC_REC_FADE && nrows > 7u ? 7u : nrows;
    for (uint r = 1; r < last; r++) {
        const __m128 v = _mm_loadu_ps(rows[r]);
        const __m128 keep = _mm_castsi128_ps(_mm_cmpeq_epi32(_mm_and_si128(_mm_set1_epi32((int)rec_bits(kind, r)), bit), bit));
        __m128 n = _mm_max_ps(_mm_min_ps(_mm_and_ps(v, _mm_cmpord_ps(v, v)), most), least);
        if (kind == PC_REC_ARCS && r == 2u) {                       /* shortest, longest - shortest | jitter */
            const __m128 l = _mm_setr_ps(PC_ARC_LEN_LIMIT, 2.0f * PC_ARC_LEN_LIMIT, PC_REC_LIMIT, PC_REC_LIMIT);
            n = _mm_max_ps(_mm_min_ps(n, l), _mm_sub_ps(_mm_setzero_ps(), l));
        }
        const int same = _mm_movemask_ps(_mm_or_ps(keep, _mm_cmpeq_ps(v, n)));
        if (__builtin_expect(same != 15, 0)) { _mm_storeu_ps(rows[r], _mm_blendv_ps(n, v, keep)); changed += (uint)__builtin_popcount(~same & 15); }
    }
    return changed;
}

static int switch_on(const char* name) { const char* e = getenv(name); return !e || e[0] != '0'; }
int pc_arcs_on(void) { static int v = -1; if (v < 0) v = switch_on("PS3_PC_ARCS"); return v; }
int pc_trails_on(void) { static int v = -1; if (v < 0) v = switch_on("PS3_PC_TRAILS"); return v; }

uint32_t pc_arcs_eval(const float (*rec)[4], uint32_t nrows, const int8_t slot[4], uint32_t nslots, float* out, uint32_t cap_verts)
{
    uint nw, nb;
    const int kind = rec_kind(rec, nrows, &nw, &nb);
    if (!kind || kind == PC_REC_FADE || !nslots || nslots > 16u) return 0;
    const uint32_t nv = pc_rec_verts(kind, nw, nb);
    if (!nv || nv > cap_verts) return 0;
    for (int k = 0; k < 4; k++) if (slot[k] >= (int)nslots) return 0;
    Eval e;
    e.rec = rec; e.slot = slot; e.nslots = nslots; e.joint = NULL; e.g_base = 0; e.g_fade = 0; e.fade = NULL;
    if (kind != PC_REC_ARCS) {
        static thread_local float (*s_fade)[4];
        static thread_local uint s_fade_id;
        const uint id = floatBitsToUint(rec[0][2]);
        if (id) {
            if (!s_fade) s_fade = (float (*)[4])_mm_malloc((size_t)PC_FADE_RECROWS * 16u, 16);
            if (s_fade && s_fade_id != id) s_fade_id = pc_arcs_take(id, s_fade, PC_FADE_RECROWS) ? id : 0u;
            if (s_fade && s_fade_id == id) { e.fade = s_fade; e.g_fade = 1u; }
        }
        for (uint i = 0; i < nw; i++) {
            e.out = out + (size_t)i * pc_rec_unit(kind, nb) * nslots * 4u;
            if (kind == PC_REC_STREAKS) e.streak_run(i); else e.trail_run(i);
        }
        return nv;
    }
    e.walks = walks_get(); e.g_pos = e.g_pos_own;
    for (uint i = 0; i < nw + nb; i++) {
        const uint v0 = i < nw ? i * PC_ARC_WVERTS : nw * PC_ARC_WVERTS + (i - nw) * PC_ARC_BVERTS;
        e.out = out + (size_t)v0 * nslots * 4u;
        e.arc_run(0u, i);
    }
    return nv;
}

uint32_t pc_arcs_indices(uint32_t whole, uint32_t branches, uint32_t* out)
{
    uint32_t k = 0, v = 0;
    for (uint32_t a = 0; a < whole + branches; a++) {
        const uint32_t n = a < whole ? PC_ARC_SEGS : PC_ARC_BSEGS;
        for (uint32_t s = 0; s < n; s++, v += 2u) {          /* the strip's own winding */
            out[k++] = v; out[k++] = v + 1u; out[k++] = v + 2u;
            out[k++] = v + 1u; out[k++] = v + 3u; out[k++] = v + 2u;
        }
        v += 2u;
    }
    return k;
}

void pc_arcs_shape(const float (*rec)[4], uint32_t nrows, uint32_t idx, uint32_t light, pc_arc_shape* o)
{
    memset(o, 0, sizeof *o);
    uint n, nw, nb;
    if (!rec_ok(rec, nrows, &n, &nw, &nb) || idx >= nw + nb) return;
    float still[PC_ARC_RECROWS(PC_ARC_MAX)][4];               /* the record without its jitter */
    memcpy(still, rec, (size_t)PC_ARC_RECROWS(n) * 16u);
    still[2][2] = still[2][3] = still[3][0] = 0.0f;
    Eval e;
    e.rec = still; e.slot = NULL; e.nslots = 0; e.out = NULL; e.joint = o->joint; e.walks = walks_get(); e.g_pos = e.g_pos_own;
    e.arc_run(0u, idx);
    const uint at = PC_ARC_HEAD + PC_ARC_ROWS * idx;
    const vec4 h1 = e.R(1), h2 = e.R(2), h3 = e.R(3), h4 = e.R(4), a0 = e.R(at), a1 = e.R(at + 1u), a2 = e.R(at + 2u), a3 = e.R(at + 3u);
    const uint b = floatBitsToUint(a1.w), segs = b & 255u;
    const bool whole = (b & 256u) != 0;
    const float per = e.arc_inv(e.arc_walk(floatBitsToUint(a0.w), segs, whole, h1.w, h2.x, h2.y));
    for (uint i = 0; i <= segs; i++) {
        const vec3 w = e.g_pos[i];
        const float u = e.arc_01(w.x * per);
        float env = min(u * h3.y + h3.z, 1.0f);
        if (whole) env *= min(u * h3.w + h4.x, 1.0f);
        const float r = fabsf(env) * sqrtf(w.y * w.y + w.z * w.z) * 0.01f;
        if (r > o->zig) o->zig = r;
    }
    if (whole && light <= segs) {
        const vec3 p0(a0.x, a0.y, a0.z), p1(a1.x, a1.y, a1.z), d0(a2.x, a2.y, a2.z), d1(a3.x, a3.y, a3.z);
        e.joint = NULL;
        const vec3 q = e.arc_ribbon(at, p0, light, false), c = e.arc_along(p0, p1 - p0, d0, d1, e.g_param);
        o->light_t = e.g_param;
        o->light_off[0] = q.x - c.x; o->light_off[1] = q.y - c.y; o->light_off[2] = q.z - c.z;
        o->length = e.g_tab[31];
    }
}

void pc_arcs_jitter(uint32_t seed, uint32_t tick, uint32_t joint, float out[3])
{
    Eval e;
    const uint j = e.arc_jseed(seed, tick);
    for (uint k = 0; k < 3u; k++) out[k] = e.arc_rnd(j, joint * 3u + k) * 2.0f - 1.0f;
}

/* ---- records to the draw thread ----------------------------------------------------------------------------------
 * A ring of PC_ARC_KEEP entries; an entry's buffer only grows, and the one it grew out of is freed one lap later (a reader
 * may still copy from it). The reader copies, then looks whether the entry still is the record it asked for. */
struct Slot { volatile uint32_t id; uint32_t nrows, cap; float (*rows)[4]; void* old; };
static Slot* s_slot;
static uint32_t s_seq;                       /* the game's main thread publishes; the ids go on for ever, 0 left out */

/* PS3_PC_ARCS_NANCHECK=1: what the bounds had to change, and whether the vertices made from the record are numbers */
static int nan_check(void)
{
    static int v = -1;
    if (v < 0) { const char* e = getenv("PS3_PC_ARCS_NANCHECK"); v = e && e[0] == '1'; if (v) fprintf(stderr, "[arcs-nan] records and their vertices are checked (PS3_PC_ARCS_NANCHECK)\n"); }
    return v;
}
static void nan_look(const float (*in)[4], const float (*rec)[4], uint32_t nrows, uint32_t changed)
{
    static const char* const name[5] = { "arcs", "arcs", "streaks", "trails", "fade picture" };
    static uint64_t n, n_changed, n_bad; static uint32_t said;
    const uint32_t kind = floatBitsToUint(rec[0][0]) >> 24;
    n++;
    if (changed) {
        n_changed++;
        for (uint32_t r = 1; r < nrows && said < 32u; r++)
            if (memcmp(in[r], rec[r], 16)) { said++; fprintf(stderr, "[arcs-nan] %s: row %u of %u was %g %g %g %g\n", name[kind <= 4u ? kind : 0u], r, nrows, (double)in[r][0], (double)in[r][1], (double)in[r][2], (double)in[r][3]); break; }
    }
    if (kind != PC_REC_FADE) {
        static float* v; static uint32_t room;
        uint a = 0, b = 0;
        const int k = rec_kind(rec, nrows, &a, &b);
        const uint32_t nv = k ? pc_rec_verts(k, a, b) : 0u;
        if (nv > room) { free(v); v = (float*)malloc((size_t)nv * 64u); room = v ? nv : 0u; }
        static const int8_t slot[4] = { 0, 1, 2, 3 };
        const uint32_t got = nv && v ? pc_arcs_eval(rec, nrows, slot, 4, v, room) : 0u;
        for (uint32_t i = 0; i < got * 16u; i++) if (!(fabsf(v[i]) < 1e30f)) { n_bad++; if (said < 32u) { said++; fprintf(stderr, "[arcs-nan] %s: vertex %u, number %u is %g\n", name[kind], i / 16u, i & 15u, (double)v[i]); } break; }
    }
    if (!(n % 20000u)) fprintf(stderr, "[arcs-nan] %llu records: %llu had numbers out of bounds, %llu gave vertices that are none\n", (unsigned long long)n, (unsigned long long)n_changed, (unsigned long long)n_bad);
}

uint32_t pc_arcs_publish(const float (*rows)[4], uint32_t nrows)
{
    if (!nrows || nrows > PC_REC_ROWS) return 0;
    Slot* tab = __atomic_load_n(&s_slot, __ATOMIC_ACQUIRE);
    if (!tab) {
        if (!(tab = (Slot*)calloc(PC_ARC_KEEP, sizeof(Slot)))) return 0;
        __atomic_store_n(&s_slot, tab, __ATOMIC_RELEASE);
    }
    uint32_t id = s_seq + 1u;
    if (!id) id = 1u + PC_ARC_KEEP;           /* (past 2^32: the same entry as id 1 would be, never 0) */
    Slot* s = &tab[id & (PC_ARC_KEEP - 1u)];
    if (s->old) { _mm_free(s->old); s->old = NULL; }
    if (s->cap < nrows) {
        uint32_t cap = s->cap ? s->cap : 32u;
        while (cap < nrows) cap *= 2u;
        float (*nb)[4] = (float (*)[4])_mm_malloc((size_t)cap * 16u, 16);
        if (!nb) return 0;
        __atomic_store_n(&s->id, 0u, __ATOMIC_RELEASE);
        s->old = s->rows; s->cap = cap;
        __atomic_store_n(&s->rows, nb, __ATOMIC_RELEASE);
    } else __atomic_store_n(&s->id, 0u, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    memcpy(s->rows, rows, (size_t)nrows * 16u);
    s->nrows = nrows;
    const uint32_t changed = pc_rec_bound(s->rows, nrows);
    if (__builtin_expect(nan_check(), 0)) nan_look(rows, s->rows, nrows, changed);
    __atomic_store_n(&s->id, id, __ATOMIC_RELEASE);
    __atomic_store_n(&s_seq, id, __ATOMIC_RELEASE);
    return id;
}
int pc_arcs_fresh(uint32_t id)
{
    const uint32_t s = __atomic_load_n(&s_seq, __ATOMIC_ACQUIRE);
    return id && s - id < PC_ARC_KEEP / 2u;
}
static Slot* slot_of(uint32_t id)
{
    Slot* tab = __atomic_load_n(&s_slot, __ATOMIC_ACQUIRE);
    if (!tab || !id) return NULL;
    Slot* s = &tab[id & (PC_ARC_KEEP - 1u)];
    return __atomic_load_n(&s->id, __ATOMIC_ACQUIRE) == id ? s : NULL;
}
uint32_t pc_arcs_take(uint32_t id, float (*dst)[4], uint32_t cap)
{
    Slot* s = slot_of(id);
    if (!s) return 0;
    const uint32_t n = s->nrows;
    const float (*rows)[4] = __atomic_load_n(&s->rows, __ATOMIC_ACQUIRE);
    if (n > cap || n > PC_REC_ROWS) return 0;
    memcpy(dst, rows, (size_t)n * 16u);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&s->id, __ATOMIC_RELAXED) != id) return 0;
    uint a, b;
    return rec_kind(dst, n, &a, &b) ? n : 0;
}
int pc_arcs_counts(uint32_t id, uint32_t* whole, uint32_t* branches)
{
    Slot* s = slot_of(id);
    if (!s) return 0;
    const float (*rows)[4] = __atomic_load_n(&s->rows, __ATOMIC_ACQUIRE);
    const uint32_t k = floatBitsToUint(rows[0][0]), w = floatBitsToUint(rows[0][1]), b = floatBitsToUint(rows[0][2]);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&s->id, __ATOMIC_RELAXED) != id) return 0;
    if (k >> 24) {
        if ((k >> 24) > PC_REC_FADE || (k & 0xFFFFFFu) > PC_PIECE_MAX || w > PC_TRAIL_STEPS) return 0;
        *whole = k & 0xFFFFFFu; *branches = w;
        return (int)(k >> 24);
    }
    if (w > PC_ARC_MAX || b > PC_ARC_MAX - w) return 0;
    *whole = w; *branches = b;
    return PC_REC_ARCS;
}
