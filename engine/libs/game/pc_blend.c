/* pc_blend.c -- drawn places: every drawn frame shows a blend of an object's last two states (pc_blend.h has the idea and
 * the contract with the skin palettes). Title knowledge for the v1.04 EBOOT (PPU-41a7d047...).
 *
 * Once per drawn frame, at the entry of the scene walk 0x2E7BEC (pcb_walk_begin):
 *   0. everything the world clock holds back is named, with what hangs on it (name_held): most of it is drawn by the SPU jobs
 *      from lists of theirs and never passes a function of the main thread;
 *   1. every object named, or looked at lately by the renderer, is compared with the world clock: a new wc_serial = a new
 *      state (newer -> older, read the game's -> newer);
 *   2. one SIMD pass, four objects at a time, blends the ones that moved (turn along the shortest arc, place and scale
 *      straight; a mirrored, sheared or squashed matrix is blended element by element);
 *   3. attached objects are put on their parent's drawn joint, models get their joints, and the blended matrices go to the
 *      object's block, which node+0xF8 and instance+0x1C point at from here on.
 * At the walk's end node+0xF8 is the game's again; instance+0x1C at the next walk's start (job 204 reads it until 0xCDE2C).
 *
 * What the jobs read of an object, and where the blended place is put for it:
 *   204 draws                       the matrices at instance+0x1C, whichever list the object came from
 *   208 which boxes are in view,    entry+8 of the zone's flat list (0x2EC214): the address of node+0xB0. It is given the
 *   209 how far: detail and fade      block's while the block is shown, so a thing is not dropped where it was an update ago
 *   210 the same for what moves     3 x 4 floats in the records at instance+0x7C..+0x8C (0x2EDD1C, 0x2EC588): a copy (carry)
 *
 * Cases:
 *   spawn, first look, a gap    older = newer: shown where it is, blending starts with its next update
 *   teleport                    faster than 4 x its last speed + 50 m/s between two states: the same
 *   attached                    blended in the space of the parent's joint, then put on the joint as it is DRAWN, so parent
 *                               and child may be in different tiers. One the clock does not know goes with its parent
 *   skinned                     every joint straight between its two places in the world, with the skin palettes' t and their
 *                               rule for a jump (pc_skin_core.h): the body, its rigid parts and what it holds are one
 *   moved between two updates   (a physics result that lands a frame later) the newer state is replaced; if it keeps
 *                               happening something else moves the object every frame: it is drawn live for a while
 *   tier change, early update   what was on the screen last frame minus the new blend = an offset that eases out in ~0.15 s,
 *                               also when nobody names the object any more (it is updated every frame now)
 *   pause                       wc_alpha stands still, so does the picture; an offset eases with game time only
 *   NaN, infinity               the object keeps the game's own matrix
 *
 *   PS3_PC_BLEND=0        nothing hooked, nothing blended
 *   PS3_PC_BLEND_LOG=<s>  a "[pcblend]" line every <s> seconds (default 30, 0 = none)
 *
 * Work per drawn frame: O(objects held back) for the comparison (three world-clock calls and 64 bytes), each once, however many
 * name it; O(blended) for the rest. A free-standing object that is updated every frame is not in the table at all: one
 * wc_tier when it is culled.
 */
#include "pc_blend.h"
#include "inf2_worldclock.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <smmintrin.h>

extern uint8_t* vm_base;
extern void* _sys_malloc(uint32_t size);              /* libs/system/sysPrxForUser.c: the guest heap; returns a guest address */

/* ---- guest memory ------------------------------------------------------------------------------------------------ */
typedef uint32_t __attribute__((aligned(1), may_alias)) u32u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const u32u*)(vm_base + ea)); }
static inline void W32(uint32_t ea, uint32_t v) { *(volatile u32u*)(vm_base + ea) = __builtin_bswap32(v); }
static inline uint32_t R8(uint32_t ea) { return *(volatile const uint8_t*)(vm_base + ea); }
static inline int gok(uint32_t ea) { return ea >= 0x10000u && ea < 0xC0000000u; }

typedef __m128 V;
typedef struct { V r[4]; } M4;                        /* rows x, y, z, position (row vectors: p' = p * M) */
static inline __m128i swap4(__m128i v) { return _mm_shuffle_epi8(v, _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)); }
static inline V ldv(const void* p) { return _mm_castsi128_ps(swap4(_mm_loadu_si128((const __m128i*)p))); }
static inline void stv(void* p, V v) { _mm_storeu_si128((__m128i*)p, swap4(_mm_castps_si128(v))); }
static inline M4 ldm(const void* p) { const uint8_t* b = (const uint8_t*)p; M4 m = {{ldv(b), ldv(b + 16), ldv(b + 32), ldv(b + 48)}}; return m; }
static inline void stm(void* p, const M4* m) { uint8_t* b = (uint8_t*)p; for (int i = 0; i < 4; i++) stv(b + 16 * i, m->r[i]); }

/* ---- vectors ----------------------------------------------------------------------------------------------------- */
#define SPL(v, i) _mm_shuffle_ps(v, v, _MM_SHUFFLE(i, i, i, i))
static inline V dot3v(V a, V b) { return _mm_dp_ps(a, b, 0x7F); }
static inline V cross3(V a, V b)
{
    const V t = _mm_sub_ps(_mm_mul_ps(a, _mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 0, 2, 1))), _mm_mul_ps(b, _mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 0, 2, 1))));
    return _mm_shuffle_ps(t, t, _MM_SHUFFLE(3, 0, 2, 1));
}
static inline V w0(V v) { return _mm_blend_ps(v, _mm_setzero_ps(), 8); }
static inline V w1(V v) { return _mm_blend_ps(v, _mm_set1_ps(1.0f), 8); }
static inline V turnv(const M4* m, V v)
{
    return _mm_add_ps(_mm_add_ps(_mm_mul_ps(m->r[0], SPL(v, 0)), _mm_mul_ps(m->r[1], SPL(v, 1))), _mm_mul_ps(m->r[2], SPL(v, 2)));
}
/* child in parent's space -> where the parent's space is (child * parent) */
static inline M4 mulm(const M4* child, const M4* parent)
{
    M4 o;
    for (int i = 0; i < 3; i++) o.r[i] = turnv(parent, child->r[i]);
    o.r[3] = _mm_add_ps(turnv(parent, child->r[3]), parent->r[3]);
    return o;
}
static inline M4 lerpm(const M4* a, const M4* b, V t)
{
    M4 o;
    for (int i = 0; i < 4; i++) o.r[i] = _mm_add_ps(a->r[i], _mm_mul_ps(_mm_sub_ps(b->r[i], a->r[i]), t));
    return o;
}
static inline M4 affine(const M4* m) { M4 o = {{w0(m->r[0]), w0(m->r[1]), w0(m->r[2]), w1(m->r[3])}}; return o; }
/* 0 = no inverse (a squashed matrix) */
static int invm(const M4* m, M4* o)
{
    const V c12 = cross3(m->r[1], m->r[2]), c20 = cross3(m->r[2], m->r[0]), c01 = cross3(m->r[0], m->r[1]);
    const float det = _mm_cvtss_f32(dot3v(c01, m->r[2]));
    if (!(fabsf(det) > 1e-18f) || !(fabsf(det) < 1e18f)) return 0;
    const V k = _mm_set1_ps(1.0f / det);
    V x = _mm_mul_ps(w0(c12), k), y = _mm_mul_ps(w0(c20), k), z = _mm_mul_ps(w0(c01), k), n = _mm_setzero_ps();
    _MM_TRANSPOSE4_PS(x, y, z, n);
    o->r[0] = x; o->r[1] = y; o->r[2] = z;
    o->r[3] = w1(_mm_sub_ps(_mm_setzero_ps(), turnv(o, m->r[3])));
    return 1;
}
static inline int finite4(const M4* m)
{
    const __m128i e = _mm_set1_epi32(0x7F800000);
    __m128i bad = _mm_setzero_si128();
    for (int i = 0; i < 4; i++) bad = _mm_or_si128(bad, _mm_cmpeq_epi32(_mm_and_si128(_mm_castps_si128(m->r[i]), e), e));
    return _mm_testz_si128(bad, bad);
}
static inline int same4(const M4* a, const M4* b)
{
    __m128i d = _mm_setzero_si128();
    for (int i = 0; i < 4; i++) d = _mm_or_si128(d, _mm_xor_si128(_mm_castps_si128(a->r[i]), _mm_castps_si128(b->r[i])));
    return _mm_testz_si128(d, d);
}

/* ---- turns ------------------------------------------------------------------------------------------------------- */
typedef struct { V q, s, p; int plain; } trs_t;       /* turn, scale, place; plain 0 = not a turn and a scale: use the matrix */
static inline V qmul(V a, V b)                         /* first b, then a */
{
    float A[4], B[4];
    _mm_storeu_ps(A, a); _mm_storeu_ps(B, b);
    return _mm_setr_ps(A[3] * B[0] + A[0] * B[3] + A[1] * B[2] - A[2] * B[1], A[3] * B[1] - A[0] * B[2] + A[1] * B[3] + A[2] * B[0],
                       A[3] * B[2] + A[0] * B[1] - A[1] * B[0] + A[2] * B[3], A[3] * B[3] - A[0] * B[0] - A[1] * B[1] - A[2] * B[2]);
}
static inline V qconj(V q) { return _mm_xor_ps(q, _mm_castsi128_ps(_mm_setr_epi32((int)0x80000000u, (int)0x80000000u, (int)0x80000000u, 0))); }
static inline V qnorm(V q)
{
    const float l2 = _mm_cvtss_f32(_mm_dp_ps(q, q, 0xFF));
    if (!(l2 > 1e-12f)) return _mm_setr_ps(0, 0, 0, 1);
    return _mm_mul_ps(q, _mm_set1_ps(1.0f / sqrtf(l2)));
}
/* the axes (rows) of a turn */
static inline void qrows(V q, V s, M4* m)
{
    float f[4], k[4];
    _mm_storeu_ps(f, q); _mm_storeu_ps(k, s);
    const float x = f[0], y = f[1], z = f[2], w = f[3];
    m->r[0] = _mm_setr_ps((1 - 2 * (y * y + z * z)) * k[0], 2 * (x * y + z * w) * k[0], 2 * (x * z - y * w) * k[0], 0);
    m->r[1] = _mm_setr_ps(2 * (x * y - z * w) * k[1], (1 - 2 * (x * x + z * z)) * k[1], 2 * (y * z + x * w) * k[1], 0);
    m->r[2] = _mm_setr_ps(2 * (x * z + y * w) * k[2], 2 * (y * z - x * w) * k[2], (1 - 2 * (x * x + y * y)) * k[2], 0);
}
static V qfrom(V n0, V n1, V n2)
{
    float a[4], b[4], c[4];
    _mm_storeu_ps(a, n0); _mm_storeu_ps(b, n1); _mm_storeu_ps(c, n2);
    const float tr = a[0] + b[1] + c[2];
    float x, y, z, w;
    if (tr > 0) { w = 1 + tr; x = b[2] - c[1]; y = c[0] - a[2]; z = a[1] - b[0]; }
    else if (a[0] >= b[1] && a[0] >= c[2]) { x = 1 + a[0] - b[1] - c[2]; y = a[1] + b[0]; z = a[2] + c[0]; w = b[2] - c[1]; }
    else if (b[1] >= c[2]) { y = 1 + b[1] - a[0] - c[2]; x = a[1] + b[0]; z = b[2] + c[1]; w = c[0] - a[2]; }
    else { z = 1 + c[2] - a[0] - b[1]; x = a[2] + c[0]; y = b[2] + c[1]; w = a[1] - b[0]; }
    return qnorm(_mm_setr_ps(x, y, z, w));
}
static trs_t split(const M4* m)
{
    trs_t o;
    float l[3];
    V n[3];
    o.p = m->r[3]; o.q = _mm_setr_ps(0, 0, 0, 1); o.s = _mm_set1_ps(1.0f); o.plain = 0;
    for (int i = 0; i < 3; i++) {
        const float l2 = _mm_cvtss_f32(dot3v(m->r[i], m->r[i]));
        if (!(l2 > 1e-12f) || !(l2 < 1e18f)) return o;                        /* squashed flat, or absurd */
        l[i] = sqrtf(l2);
        n[i] = _mm_mul_ps(w0(m->r[i]), _mm_set1_ps(1.0f / l[i]));
    }
    if (!(_mm_cvtss_f32(dot3v(cross3(n[0], n[1]), n[2])) > 0.0f)) return o;    /* mirrored */
    if (fabsf(_mm_cvtss_f32(dot3v(n[0], n[1]))) > 2e-3f || fabsf(_mm_cvtss_f32(dot3v(n[1], n[2]))) > 2e-3f ||
        fabsf(_mm_cvtss_f32(dot3v(n[2], n[0]))) > 2e-3f) return o;              /* sheared */
    o.s = _mm_setr_ps(l[0], l[1], l[2], 0);
    o.q = qfrom(n[0], n[1], n[2]);
    o.plain = 1;
    return o;
}

/* ---- the SIMD pass: four objects at a time ------------------------------------------------------------------------- */
typedef struct { const trs_t* a; const trs_t* b; float t; M4* out; } blend_job_t;
static void blend4(const blend_job_t* j)
{
#define GATHER(X, Y, Z, W, w_, f_) V X = j[0].w_->f_, Y = j[1].w_->f_, Z = j[2].w_->f_, W = j[3].w_->f_; _MM_TRANSPOSE4_PS(X, Y, Z, W)
    GATHER(ax, ay, az, aw, a, q); GATHER(bx, by, bz, bw, b, q);
    GATHER(px, py, pz, pw, a, p); GATHER(ex, ey, ez, ew, b, p);
    GATHER(sx, sy, sz, sw, a, s); GATHER(gx, gy, gz, gw, b, s);
#undef GATHER
    (void)sw; (void)gw; (void)pw;
    const V t = _mm_setr_ps(j[0].t, j[1].t, j[2].t, j[3].t), one = _mm_set1_ps(1.0f), u = _mm_sub_ps(one, t);
#define MADD(a_, b_, c_) _mm_add_ps(_mm_mul_ps(a_, b_), c_)
    const V d = MADD(ax, bx, MADD(ay, by, MADD(az, bz, _mm_mul_ps(aw, bw))));
    const V tb = _mm_xor_ps(t, _mm_and_ps(d, _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000u))));    /* the shorter way round */
    V x = MADD(ax, u, _mm_mul_ps(bx, tb)), y = MADD(ay, u, _mm_mul_ps(by, tb)), z = MADD(az, u, _mm_mul_ps(bz, tb)), w = MADD(aw, u, _mm_mul_ps(bw, tb));
    const V l2 = _mm_max_ps(MADD(x, x, MADD(y, y, MADD(z, z, _mm_mul_ps(w, w)))), _mm_set1_ps(1e-12f));
    const V k = _mm_div_ps(one, _mm_sqrt_ps(l2));
    x = _mm_mul_ps(x, k); y = _mm_mul_ps(y, k); z = _mm_mul_ps(z, k); w = _mm_mul_ps(w, k);
#define LERP(a_, b_) MADD(_mm_sub_ps(b_, a_), t, a_)
    const V sX = LERP(sx, gx), sY = LERP(sy, gy), sZ = LERP(sz, gz);
    const V x2 = _mm_add_ps(x, x), y2 = _mm_add_ps(y, y), z2 = _mm_add_ps(z, z);
    const V xx = _mm_mul_ps(x, x2), yy = _mm_mul_ps(y, y2), zz = _mm_mul_ps(z, z2), xy = _mm_mul_ps(x, y2), xz = _mm_mul_ps(x, z2),
            yz = _mm_mul_ps(y, z2), xw = _mm_mul_ps(w, x2), yw = _mm_mul_ps(w, y2), zw = _mm_mul_ps(w, z2), n = _mm_setzero_ps();
    V r[4][4] = {
        {_mm_mul_ps(_mm_sub_ps(one, _mm_add_ps(yy, zz)), sX), _mm_mul_ps(_mm_add_ps(xy, zw), sX), _mm_mul_ps(_mm_sub_ps(xz, yw), sX), n},
        {_mm_mul_ps(_mm_sub_ps(xy, zw), sY), _mm_mul_ps(_mm_sub_ps(one, _mm_add_ps(xx, zz)), sY), _mm_mul_ps(_mm_add_ps(yz, xw), sY), n},
        {_mm_mul_ps(_mm_add_ps(xz, yw), sZ), _mm_mul_ps(_mm_sub_ps(yz, xw), sZ), _mm_mul_ps(_mm_sub_ps(one, _mm_add_ps(xx, yy)), sZ), n},
        {LERP(px, ex), LERP(py, ey), LERP(pz, ez), ew}};
#undef LERP
#undef MADD
    for (int i = 0; i < 4; i++) {
        _MM_TRANSPOSE4_PS(r[i][0], r[i][1], r[i][2], r[i][3]);
        for (int o = 0; o < 4; o++) j[o].out->r[i] = r[i][o];
    }
}
static void blend_all(blend_job_t* j, uint32_t n)
{
    static M4 waste[3];
    for (uint32_t i = n; i & 3u; i++) { j[i] = j[n - 1]; j[i].out = &waste[(i & 3u) - 1u]; }   /* fill the last four up */
    for (uint32_t i = 0; i < n; i += 4) blend4(j + i);
}

/* ---- matrix blocks: guest memory the draw code and the SPU jobs read, and beside it the last two states of the joints ---- */
#ifndef PCB_CHUNK
#define PCB_CHUNK (4u << 20)                            /* guest bytes taken at a time: 65,536 matrices */
#endif
#define PCB_CHUNKS 16u
#define PCB_CLASSES 12u                                 /* 1, 2, 4 .. 2048 matrices */
static struct { uint32_t base; uint8_t* host; } s_chunk[PCB_CHUNKS];
static uint32_t s_chunks, s_fill = PCB_CHUNK;           /* the last chunk's used bytes */
static uint32_t s_free[PCB_CLASSES];                    /* lists through each free block's first word (host side) */
static inline int chunk_of(uint32_t ea)
{
    for (uint32_t i = 0; i < s_chunks; i++) if (ea - s_chunk[i].base < PCB_CHUNK) return (int)i;
    return -1;
}
static inline int ours(uint32_t ea) { return chunk_of(ea) >= 0; }
static int chunk_new(void)
{
    if (s_chunks == PCB_CHUNKS) return 0;
    const uint32_t raw = (uint32_t)(uintptr_t)_sys_malloc(PCB_CHUNK + 128u);
    uint8_t* host = raw ? (uint8_t*)calloc(2, PCB_CHUNK) : NULL;
    if (!host) return 0;
    s_chunk[s_chunks].base = (raw + 127u) & ~127u;
    s_chunk[s_chunks].host = host;
    s_chunks++;
    s_fill = 0;
    return 1;
}
static uint32_t class_of(uint32_t n) { uint32_t k = 0; while ((1u << k) < n) k++; return k; }
static uint32_t block_new(uint32_t k, uint8_t** host)
{
    uint32_t ea = 0;
    if (k >= PCB_CLASSES) return 0;
    if (s_free[k]) {
        ea = s_free[k];
        const int c = chunk_of(ea);
        *host = s_chunk[c].host + 2u * (size_t)(ea - s_chunk[c].base);
        memcpy(&s_free[k], *host, 4);
        return ea;
    }
    const uint32_t bytes = 64u << k;
    if (s_fill + bytes > PCB_CHUNK && !chunk_new()) return 0;
    ea = s_chunk[s_chunks - 1].base + s_fill;
    *host = s_chunk[s_chunks - 1].host + 2u * (size_t)s_fill;
    s_fill += bytes;
    return ea;
}
static void block_free(uint32_t ea, uint32_t k, uint8_t* host) { memcpy(host, &s_free[k], 4); s_free[k] = ea; }

/* ---- the objects --------------------------------------------------------------------------------------------------- */
#ifndef PCB_CAP
#define PCB_CAP 16384u                                  /* far past any scene; memory is only touched when used */
#endif
#define PCB_HASH (PCB_CAP * 2u)
#define KEEP_FRAMES 8u                                  /* not looked at for this long: its states are no longer followed */
#define DROP_FRAMES 1200u                               /* its place in the table is given back */
#define MAX_INST 4
#define LIVE_FRAMES 30u                                 /* something else moves it every frame: drawn live for this long, */
#define LIVE_MOST 3840u                                 /* twice as long every time it turns out so again */
#define NO_TIER 0xFF                                    /* nothing usable at the node: the game's own matrix */
#define LONG_AGO (S.frame - 100u)

typedef struct {
    M4 m0, m1;                                          /* older, newer state in its own space (the parent joint's when attached) */
    M4 w0, w1;                                          /* the same in the world */
    trs_t s0, s1;                                       /* m0, m1 as turn, scale, place */
    M4 l;                                               /* this frame's place in its own space */
    M4 shown;                                           /* last frame's */
    V off_p, off_q;                                     /* the offset that eases out */
    uint8_t* host;                                      /* the joints' two states, as the game stores them: [n x 64][n x 64] */
    uint32_t node, vtable, matrices, n;                 /* node + 0, + 0xF8, + 0xFC */
    uint32_t block, block_class;
    uint32_t inst[MAX_INST], inst_at[MAX_INST];         /* its draw instances; the frame each was pointed at the block */
    uint32_t parent, serial, body, driven;
    int32_t joint;
    uint32_t touched, updated, resolved, shown_at, live_until;   /* frame numbers */
    uint32_t live_index;                                /* in s_live */
    uint32_t list_at, list_wait;                        /* its first entry in the zone's flat list; no search before this frame */
    float t, age, span, speed;                          /* age: since the newer state; span: between the two */
    uint16_t live_len;
    uint8_t tier, have, attached, skinned, moved, joints_moved, changes, event, easing, fields, active, snapped;
} obj_t;

static struct {
    int on, installed, window, clocked, full;
    uint32_t frame, asked;                              /* asked: the last frame the skin palettes asked for pcb_skin */
    float dt, real;                                     /* the frame: the game's seconds, seconds */
    pcb_stats_t st;
} S;
static obj_t* s_obj;
static uint32_t s_obj_n, *s_obj_free, s_obj_free_n;
static uint32_t* s_hash;                                /* node -> index + 1, linear probing */
static uint32_t* s_live, s_live_n;
static blend_job_t* s_jobs;
static struct { uint32_t inst, node, ea; } *s_inst_flip;
static struct { uint32_t node, orig, ea; } *s_node_flip;
static struct { uint32_t list, at, rec, node, ea; } *s_list_flip;
static uint32_t s_inst_flips, s_node_flips, s_list_flips;
static uint32_t s_last_inst;

static inline uint32_t mix(uint32_t node) { return (node >> 4) * 2654435761u; }
static inline uint32_t hash_of(uint32_t node) { return mix(node) >> (32 - __builtin_ctz(PCB_HASH)); }
static obj_t* find(uint32_t node)
{
    if (!s_hash) return NULL;
    for (uint32_t h = hash_of(node);; h = (h + 1) & (PCB_HASH - 1)) {
        const uint32_t i = s_hash[h];
        if (!i) return NULL;
        if (s_obj[i - 1].node == node) return &s_obj[i - 1];
    }
}
static int tables(void)
{
    if (s_obj) return 1;
    s_obj = (obj_t*)_mm_malloc(sizeof(obj_t) * PCB_CAP, 64);
    s_obj_free = (uint32_t*)malloc(4u * PCB_CAP);
    s_hash = (uint32_t*)calloc(PCB_HASH, 4);
    s_live = (uint32_t*)malloc(4u * PCB_CAP);
    s_jobs = (blend_job_t*)malloc(sizeof(blend_job_t) * (PCB_CAP + 4u));
    s_inst_flip = malloc(sizeof *s_inst_flip * PCB_CAP * MAX_INST);
    s_node_flip = malloc(sizeof *s_node_flip * PCB_CAP);
    s_list_flip = malloc(sizeof *s_list_flip * PCB_CAP);
    if (s_obj && s_obj_free && s_hash && s_live && s_jobs && s_inst_flip && s_node_flip && s_list_flip && chunk_new()) return 1;
    fprintf(stderr, "[pcblend] no memory for the tables: objects are drawn where their last update left them\n");
    S.on = 0;
    return 0;
}
static obj_t* add(uint32_t node)
{
    uint32_t i;
    if (s_obj_free_n) i = s_obj_free[--s_obj_free_n];
    else if (s_obj_n < PCB_CAP) i = s_obj_n++;
    else { S.st.lost++; return NULL; }
    obj_t* o = &s_obj[i];
    memset(o, 0, sizeof *o);
    o->node = node;
    o->touched = S.frame;
    o->updated = o->resolved = o->shown_at = LONG_AGO;
    o->live_index = s_live_n;
    s_live[s_live_n++] = i;
    uint32_t h = hash_of(node);
    while (s_hash[h]) h = (h + 1) & (PCB_HASH - 1);
    s_hash[h] = i + 1;
    S.st.tracked++;
    return o;
}
static void drop(obj_t* o)
{
    const uint32_t i = (uint32_t)(o - s_obj);
    if (o->block) block_free(o->block, o->block_class, o->host);
    uint32_t h = hash_of(o->node);
    while (s_hash[h] != i + 1) h = (h + 1) & (PCB_HASH - 1);
    s_hash[h] = 0;
    for (uint32_t k = (h + 1) & (PCB_HASH - 1); s_hash[k]; k = (k + 1) & (PCB_HASH - 1)) {   /* close the gap */
        const uint32_t v = s_hash[k];
        s_hash[k] = 0;
        uint32_t p = hash_of(s_obj[v - 1].node);
        while (s_hash[p]) p = (p + 1) & (PCB_HASH - 1);
        s_hash[p] = v;
    }
    const uint32_t last = s_live[--s_live_n];
    s_live[o->live_index] = last;
    s_obj[last].live_index = o->live_index;
    o->node = 0;
    s_obj_free[s_obj_free_n++] = i;
}

/* the game's own pointer to a node's matrices, also while ours is in its place */
static inline uint32_t game_matrices(uint32_t node)
{
    const uint32_t ea = R32(node + 0xF8u);
    if (S.window && ours(ea)) { const obj_t* o = find(node); return o ? o->matrices : 0; }
    return ea;
}

/* Whose updates the object follows. The world tick runs what hangs together in the same frame and asks the clock about one
 * of them: one the clock has not heard of goes with what it hangs on. */
uint32_t pcb_clock(uint32_t node)
{
    uint32_t e = node;
    for (int d = 0; d < 8; d++) {
        if (wc_serial(e)) return e;
        if (!R8(e + 0x64u)) break;
        e = R32(e + 0x1Cu);
        if (!gok(e)) break;
    }
    return node;
}
/* what became of the draws looked at and of what the clock holds back (the log line) */
enum { Q_ASKED, Q_NO_WINDOW, Q_SAME, Q_NO_NODE, Q_UNKNOWN, Q_EVERY, Q_FOLLOWED, Q_HELD, Q_HUNG, Q_HIDDEN, Q_BARE, Q_N };
static uint64_t s_q[Q_N];
static inline int held_back(uint32_t clock) { return wc_serial(clock) != 0 && wc_tier(clock) != WC_EVERY_FRAME; }

/* ---- the two kinds of node that own a draw instance (0x138D34 has no other callers) ------------------------------------- */
#define HOLDER 0x0032771Cu                              /* vtable + 0x98 of an entity: its instance at + 0x128 (0x32ABBC), what hangs */
                                                        /* on it at + 0x110 -> child + 0x20 -> .., updated with it (0x32771C) */
#define SWAYING 0x0093FC70u                             /* the vtable of the things that sway: at + 0x1A0 (0x1B3A1C) */
static int entity(uint32_t node)
{
    const uint32_t vt = R32(node);
    if (!gok(vt)) return 0;
    const uint32_t d = R32(vt + 0x98u);
    return gok(d) && R32(d) == HOLDER;
}
static uint32_t instance_of(uint32_t node)
{
    const uint32_t inst = R32(node) == SWAYING ? R32(node + 0x1A0u) : entity(node) ? R32(node + 0x128u) : 0;
    return gok(inst) && R32(inst + 0x50u) == node ? inst : 0;
}

/* ---- reading a state ------------------------------------------------------------------------------------------------ */
#define PLAIN_LOCAL 0x004ABB84u                         /* the plain node's getLocalMatrix (vtable + 0x54) */
static int plain_node(uint32_t node)
{
    const uint32_t vt = R32(node);
    if (!gok(vt)) return 0;
    const uint32_t d = R32(vt + 0x54u);
    return gok(d) && R32(d) == PLAIN_LOCAL;
}
/* a node's place in its parent from its own fields, as 0x4ABB84 makes it: scale, turn, offset, around the pivot */
static int local_of(uint32_t node, M4* m)
{
    const uint32_t pivot = R32(node + 0x14u);
    if (!gok(pivot)) return 0;
    qrows(ldv(vm_base + node + 0x80u), ldv(vm_base + node + 0x70u), m);
    const V back = turnv(m, _mm_sub_ps(_mm_setzero_ps(), ldv(vm_base + pivot + 0x70u)));
    m->r[3] = w1(_mm_add_ps(_mm_add_ps(back, ldv(vm_base + pivot + 0x80u)), ldv(vm_base + node + 0x90u)));
    return 1;
}
typedef struct { M4 w, m; uint32_t parent; int32_t joint; int attached; } state_t;
/* 0 = nothing usable there */
static int read_state(obj_t* o, state_t* s)
{
    const uint32_t node = o->node;
    s->attached = 0; s->parent = 0; s->joint = -1;
    if (o->fields) {                                    /* a helper node: its matrix is made when somebody asks (0x4AB55C) */
        if (!local_of(node, &s->w)) return 0;
    } else {
        s->w = ldm(vm_base + o->matrices);
    }
    if (!finite4(&s->w)) return 0;
    s->m = s->w;
    if (!o->skinned && R8(node + 0x64u)) {              /* (a skin's palette is in the world: so is all of the model) */
        const uint32_t p = R32(node + 0x1Cu);
        const int32_t j = (int32_t)R32(node + 0x60u);
        if (gok(p) && j >= -1 && (uint32_t)(j + 1) < R32(p + 0xFCu) && gok(game_matrices(p)) && plain_node(node) && local_of(node, &s->m) && finite4(&s->m)) {
            s->attached = 1; s->parent = p; s->joint = j;
        } else s->m = s->w;
    }
    return 1;
}
static inline size_t joints_size(const obj_t* o) { return 64u * (size_t)o->n; }
static inline uint8_t* newer_joints(const obj_t* o) { return o->host + joints_size(o); }

static void restart(obj_t* o) { o->have = 0; o->easing = 0; o->event = 0; o->shown_at = LONG_AGO; }

/* the instances that are still this node's: a destroyed one has no node any more (pcb_forget) */
static int keep_instances(obj_t* o)
{
    int n = 0;
    for (int k = 0; k < MAX_INST; k++) {
        const uint32_t inst = o->inst[k], at = o->inst_at[k];
        o->inst[k] = 0;
        if (inst && R32(inst + 0x50u) == o->node) { o->inst[n] = inst; o->inst_at[n++] = at; }
    }
    return n;
}
/* the node is not the one we know (its memory was used again), or its matrices moved: start over */
static int same_node(obj_t* o)
{
    const uint32_t node = o->node, vt = R32(node);
    if (!gok(vt)) return 0;
    uint32_t n = 1, ea = 0;
    if (!o->fields) {
        ea = R32(node + 0xF8u); n = R32(node + 0xFCu);
        if (!gok(ea) || ours(ea) || n == 0 || n > 2048u) return 0;
    }
    if (vt != o->vtable || ea != o->matrices || n != o->n) {
        if (o->block && class_of(n) != o->block_class) { block_free(o->block, o->block_class, o->host); o->block = 0; }
        if (!o->block) {
            o->block_class = class_of(n);
            o->block = block_new(o->block_class, &o->host);
            if (!o->block) { S.st.lost++; o->vtable = 0; return 0; }
        }
        o->vtable = vt; o->matrices = ea; o->n = n;
        o->live_until = S.frame; o->live_len = 0; o->speed = 0; o->changes = 0;
        restart(o);
        keep_instances(o);
    }
    if (o->n > 1) {
        const uint32_t inst = o->inst[0] ? o->inst[0] : instance_of(node);
        const uint8_t skinned = gok(inst) && R32(inst + 0x50u) == node ? R32(inst + 4u) != 0 : o->skinned;
        const uint32_t body = skinned ? R32(node + 0x14u) : 0, driven = skinned ? R32(node + 0x1D8u) != 0 : 0;
        if (skinned != o->skinned || body != o->body || driven != o->driven) restart(o);   /* another body; moved by another now */
        o->skinned = skinned; o->body = body; o->driven = driven;
    } else o->skinned = 0;
    return 1;
}

/* ---- 1. one object against the world clock --------------------------------------------------------------------------- */
static inline float unit(float v) { return v >= 1.0f ? 1.0f : v > 0.0f ? v : v == v ? 0.0f : 1.0f; }   /* a NaN: the newer state */
static float distance(V a, V b) { const V d = _mm_sub_ps(a, b); return sqrtf(_mm_cvtss_f32(dot3v(d, d))); }

/* From one state to the next further than an object can go in that time: it was put there. A skinned object has the rule it
 * shares with its body (pc_blend.h). */
static int jumped(const obj_t* o, const M4* from, const M4* to, float span)
{
    if (o->skinned) {
        float a[4][4], b[4][4];
        for (int i = 0; i < 4; i++) { _mm_storeu_ps(a[i], from->r[i]); _mm_storeu_ps(b[i], to->r[i]); }
        return pcb_put_there(a, b, span) != PCB_GOES_ON;
    }
    const float d = distance(from->r[3], to->r[3]);
    return !(d <= (span > 1.0f / 30.0f ? span : 1.0f / 30.0f) * (4.0f * o->speed + 5000.0f));
}
/* s is the newer state now; the older one stays, unless there is nothing to blend from */
static void arrived(obj_t* o, const state_t* s, int put_there)
{
    if (put_there) {
        o->w0 = s->w; o->m0 = s->m; o->s0 = split(&s->m);
        o->speed = 0;
        restart(o); o->have = 1;
        S.st.teleports++;
    } else {
        o->speed = distance(o->m0.r[3], s->m.r[3]) / (o->span > 1.0f / 30.0f ? o->span : 1.0f / 30.0f);
    }
    o->w1 = s->w; o->m1 = s->m; o->s1 = split(&s->m);
    o->moved = !same4(&o->m0, &o->m1);
    if (o->n > 1) {
        memcpy(newer_joints(o), vm_base + o->matrices, joints_size(o));
        if (put_there) memcpy(o->host, newer_joints(o), joints_size(o));
        o->joints_moved = memcmp(o->host, newer_joints(o), joints_size(o)) != 0;
    }
}
/* no two states to blend: the game's own, this frame */
static void live(obj_t* o, const state_t* s)
{
    if (o->have) o->event = 1;                          /* it was behind by up to one update */
    o->have = 0; o->moved = 0; o->joints_moved = 0; o->t = 1;
    o->w1 = s->w; o->m1 = s->m; o->l = s->m;
}

/* returns 1 when the place is left to the SIMD pass (o->t between the two states) */
static int follow(obj_t* o)
{
    static const float per_second[4] = {60.0f, 30.0f, 15.0f, 7.5f};
    state_t s;
    o->updated = S.frame;
    o->active = 0;
    if (!same_node(o) || !read_state(o, &s)) { restart(o); o->tier = NO_TIER; return 0; }
    if (s.attached != o->attached || s.parent != o->parent || s.joint != o->joint) {   /* picked up, put down, another hand */
        restart(o);
        o->attached = (uint8_t)s.attached; o->parent = s.parent; o->joint = s.joint;
    }
    const uint32_t clock = pcb_clock(o->node), serial = wc_serial(clock);
    const uint8_t tier = serial ? (uint8_t)(wc_tier(clock) & 3) : WC_EVERY_FRAME, was = o->tier;   /* unknown: nobody holds it back */
    float t = unit(wc_alpha(clock));
    o->tier = tier;
    if (tier == WC_EVERY_FRAME || (int32_t)(o->live_until - S.frame) > 0) { live(o, &s); o->serial = serial; return 0; }
    o->age += S.dt;
    if (!o->have) {                                     /* the first state */
        o->m0 = o->m1 = s.m; o->w0 = o->w1 = s.w; o->s0 = o->s1 = split(&s.m);
        if (o->n > 1) { memcpy(o->host, vm_base + o->matrices, joints_size(o)); memcpy(newer_joints(o), o->host, joints_size(o)); }
        o->have = 1; o->moved = 0; o->joints_moved = 0; o->changes = 0;
        o->speed = 0; o->age = 0; o->span = 0;
        o->serial = serial; o->t = t; o->l = s.m;
        if (o->easing) o->event = 1;                    /* (from every frame to a tier with an offset still on its way out) */
        S.st.snaps++;
        return 0;
    }
    if (serial != o->serial) {
        /* a new state: the newer one becomes the older one. When it came early (promoted, hit) the picture had not got
         * there yet: more was left than this frame's share of the interval (which is real time: in slow motion the game's
         * frame is short, and every update would look early) */
        if (tier != was || o->t + 1.5f * S.real * per_second[was & 3u] + 0.05f < 1.0f) o->event = 1;
        o->span = o->age; o->age = 0; o->changes = 0;
        o->serial = serial;
        const int far = jumped(o, &o->m1, &s.m, o->span);
        o->w0 = o->w1; o->m0 = o->m1; o->s0 = o->s1;
        if (o->n > 1) memcpy(o->host, newer_joints(o), joints_size(o));
        arrived(o, &s, far);
    } else {
        if (!same4(&s.m, &o->m1) || (o->n > 1 && memcmp(vm_base + o->matrices, newer_joints(o), joints_size(o)) != 0)) {
            /* moved without an update: a result that came a frame later. Once more in the same interval: it is moved
             * every frame by something else, and blending would only drag behind that */
            if (++o->changes >= 2 && !o->skinned) {
                o->live_len = (uint16_t)(!o->live_len ? LIVE_FRAMES : o->live_len < LIVE_MOST ? 2u * o->live_len : LIVE_MOST);
                o->live_until = S.frame + o->live_len;
                live(o, &s);
                return 0;
            }
            if (o->moved) o->event = 1;
            arrived(o, &s, o->skinned ? jumped(o, &o->m1, &s.m, o->age < 0.25f ? o->age : 0.25f) : jumped(o, &o->m0, &s.m, o->span));
        }
        if (tier != was) o->event = 1;                  /* the clock may count its interval differently from here */
        else if (t < o->t && !o->skinned) t = o->t;     /* never backwards inside one interval */
    }
    if (o->skinned) t = pcb_share(t);
    o->t = t;
    if (!o->moved || t >= 1.0f) { o->l = o->m1; return 0; }
    if (o->skinned || !o->s0.plain || !o->s1.plain) { o->l = lerpm(&o->m0, &o->m1, _mm_set1_ps(t)); return 0; }
    return 1;
}

/* ---- the offset: what was on the screen, easing out -------------------------------------------------------------------
 * For a skinned object only while the skin palettes ask for it (pcb_skin), and its place only: they add it to the body. */
static void ease(obj_t* o)
{
    if (o->tier == NO_TIER) return;
    if (o->skinned && S.frame - S.asked > 2u) o->event = o->easing = 0;
    if (o->event || o->easing) {
        const trs_t to = split(&o->l);
        const int turn = to.plain && !o->skinned;
        if (o->event) {
            o->event = 0; o->easing = 0;
            if (o->shown_at == S.frame - 1u) {
                const trs_t was = split(&o->shown);
                o->off_p = w0(_mm_sub_ps(was.p, to.p));
                o->off_q = turn && was.plain ? qnorm(qmul(was.q, qconj(to.q))) : _mm_setr_ps(0, 0, 0, 1);
                if (_mm_cvtss_f32(SPL(o->off_q, 3)) < 0.0f) o->off_q = _mm_sub_ps(_mm_setzero_ps(), o->off_q);
                const float far = sqrtf(_mm_cvtss_f32(dot3v(o->off_p, o->off_p)));
                o->easing = far < 500.0f && (far > 0.05f || _mm_cvtss_f32(SPL(o->off_q, 3)) < 0.999999f);   /* 5 m: the game made that jump */
                if (o->easing) S.st.eased++;
            }
        } else {
            const float x = S.dt * 20.0f, f = 1.0f / (1.0f + x + 0.5f * x * x);
            const V k = _mm_set1_ps(f);
            o->off_p = _mm_mul_ps(o->off_p, k);
            o->off_q = qnorm(_mm_add_ps(_mm_mul_ps(o->off_q, k), _mm_setr_ps(0, 0, 0, 1.0f - f)));
            if (_mm_cvtss_f32(dot3v(o->off_p, o->off_p)) < 0.0025f && _mm_cvtss_f32(SPL(o->off_q, 3)) > 0.999999f) o->easing = 0;   /* half a millimetre */
        }
        if (o->easing) {
            const V place = _mm_add_ps(o->l.r[3], o->off_p);
            if (turn) qrows(qnorm(qmul(o->off_q, to.q)), to.s, &o->l);
            o->l.r[3] = place;
        }
    }
    o->shown = o->l;
    o->shown_at = S.frame;
}

/* ---- 3. where it is drawn --------------------------------------------------------------------------------------------- */
static void drive(obj_t* o);
static obj_t* look(uint32_t node, int fields, int depth)
{
    obj_t* o = find(node);
    if (!o) {
        if (!held_back(pcb_clock(node))) {               /* updated every frame: only what it hangs on can be behind */
            if (!R8(node + 0x64u) || depth >= 8) return NULL;
            const uint32_t p = R32(node + 0x1Cu);
            if (!gok(p) || !look(p, 0, depth + 1)) return NULL;
        }
        if (!(o = add(node))) return NULL;
        o->fields = (uint8_t)fields;
    } else if (o->updated != S.frame || o->tier != WC_EVERY_FRAME || o->easing || o->active) {   /* else: let it go */
        o->touched = S.frame;
    }
    return o;
}

static void flip_node(obj_t* o)
{
    if (!S.window || o->fields || R32(o->node + 0xF8u) != o->matrices) return;
    W32(o->node + 0xF8u, o->block);
    s_node_flip[s_node_flips].node = o->node; s_node_flip[s_node_flips].orig = o->matrices; s_node_flip[s_node_flips].ea = o->block;
    s_node_flips++;
}
/* the five drawn things that keep a copy of their object's joint, 3 x 4 floats at +0x10 (0x2EC588 writes them) */
static void carry(uint32_t inst, uint32_t matrices, uint32_t n)
{
    const uint32_t k = (uint32_t)((int32_t)(int16_t)(R32(inst + 0x5Cu) >> 16) + 1);
    if (k >= n) return;
    for (uint32_t s = 0x7Cu; s <= 0x8Cu; s += 4) {
        const uint32_t d = R32(inst + s);
        if (!gok(d)) continue;
        for (uint32_t i = 0; i < 4; i++) memcpy(vm_base + d + 0x10u + 12u * i, vm_base + matrices + 64u * k + 16u * i, 12);
    }
}
static void flip_inst(obj_t* o, int k)
{
    const uint32_t inst = o->inst[k];
    if (o->inst_at[k] == S.frame || !inst || R32(inst + 0x50u) != o->node || s_inst_flips >= PCB_CAP * MAX_INST) return;
    const uint32_t now = R32(inst + 0x1Cu);
    if (now != o->matrices && now != o->block) return;   /* (the block: made from node + 0xF8 inside the walk) */
    o->inst_at[k] = S.frame;
    W32(inst + 0x1Cu, o->block);
    carry(inst, o->block, o->n);
    s_inst_flip[s_inst_flips].inst = inst; s_inst_flip[s_inst_flips].node = o->node; s_inst_flip[s_inst_flips].ea = o->block;
    s_inst_flips++;
}

/* A zone's flat list (0x2EC214): 28 bytes per set of boxes, + 0 the registration, + 4 the draw instance, + 8 the address of
 * the matrix the jobs 208 and 209 measure with. An entry's place changes when another one is taken out (0x2EC100: the last
 * one goes there), the list's when it grows (0x6A3548). */
#define ENTRY 28u
#define LIST_MOST 65536u
static uint32_t list_of(uint32_t node)                  /* the zone it is in, as 0x2EBF8C finds it */
{
    uint32_t e = R32(node + 0x18u);
    for (int d = 0; d < 32 && gok(e); d++, e = R32(e + 0x18u)) {
        const uint32_t a = R32(e + 0x14u), z = gok(a) ? R32(a + 8u) : 0;
        if (!gok(z)) return 0;
        if (R8(z + 0x4Fu) == 2u) continue;
        const uint32_t list = R32(z + 0x9Cu);
        return gok(list) ? list : 0;
    }
    return 0;
}
static void flip_listed(obj_t* o)
{
    const uint32_t node = o->node, rec = entity(node) ? R32(node + 0x1C8u) : 0;
    if (!gok(rec) || R32(rec) != node || (int32_t)(o->list_wait - S.frame) > 0) return;
    const uint32_t list = list_of(node), data = list ? R32(list + 0x5Cu) : 0, n = list ? R32(list + 0x60u) : 0;
    uint32_t left = R32(rec + 0xCu), at = o->list_at < n ? o->list_at : 0, first = LIST_MOST;
    if (gok(data) && n <= LIST_MOST)
        for (uint32_t i = 0; i < n && left; i++, at = at + 1u < n ? at + 1u : 0) {   /* (they were put there one after the other) */
            const uint32_t e = data + ENTRY * at;
            if (R32(e) != rec) continue;
            left--;
            if (first == LIST_MOST) first = at;
            if (R32(e + 8u) != node + 0xB0u || s_list_flips == PCB_CAP) continue;
            W32(e + 8u, o->block);
            s_list_flip[s_list_flips].list = list; s_list_flip[s_list_flips].at = at; s_list_flip[s_list_flips].rec = rec;
            s_list_flip[s_list_flips].node = node; s_list_flip[s_list_flips].ea = o->block;
            s_list_flips++;
            S.st.listed++;
        }
    o->list_at = first < LIST_MOST ? first : 0;
    if (left) o->list_wait = S.frame + 60u;             /* not (all) on the list: the whole of it is not read every frame */
}
/* the game has just put a node's entries at the end of a list that had n */
static void put_on_list(uint32_t node, uint32_t n)
{
    obj_t* o = gok(node) ? find(node) : NULL;
    if (o) { o->list_at = n; o->list_wait = S.frame; }
}

/* a skinned model, all of its matrices: the skin palettes' formula (pc_blend.h) */
static void skinned_joints(obj_t* o)
{
    const uint8_t* older = o->host;
    const uint8_t* newer = o->have ? newer_joints(o) : vm_base + o->matrices;
    uint8_t* out = vm_base + o->block;
    const int two = o->have && o->joints_moved && o->t < 1.0f;
    const V t = _mm_set1_ps(o->t), move = o->easing ? w0(o->off_p) : _mm_setzero_ps();
    for (uint32_t i = 0; i < o->n; i++) {
        const M4 b = ldm(newer + 64u * i);
        M4 r = b;
        if (two) { const M4 a = ldm(older + 64u * i); r = lerpm(&a, &b, t); }
        r.r[3] = _mm_add_ps(r.r[3], move);
        for (int k = 0; k < 4; k++) r.r[k] = _mm_blend_ps(r.r[k], b.r[k], 8);          /* the game's own last column */
        if (!finite4(&r)) r = b;
        stm(out + 64u * i, &r);
    }
    S.st.joints += o->n;
}
/* a thing with moving parts (a car's wheels, a door, a rotor): each part relative to its root, on the drawn root; turned,
 * not squashed. 0 = a root without an inverse */
static int parts(obj_t* o, const M4* root)
{
    const uint8_t* older = o->host;
    const uint8_t* newer = o->have ? newer_joints(o) : vm_base + o->matrices;
    uint8_t* out = vm_base + o->block;
    const int two = o->have && o->joints_moved && o->t < 1.0f;
    const V t = _mm_set1_ps(o->t);
    const M4 n1 = affine(&o->w1), n0 = affine(&o->w0);
    M4 i1, i0;
    if (!invm(&n1, &i1) || (two && !invm(&n0, &i0))) return 0;
    for (uint32_t i = 1; i < o->n; i++) {
        const M4 b = ldm(newer + 64u * i);
        const M4 bb = affine(&b);
        M4 r = mulm(&bb, &i1);                          /* in the root's space */
        if (two) {
            const M4 a = ldm(older + 64u * i), aa = affine(&a), y = r, x = mulm(&aa, &i0);
            const trs_t p = split(&x), q = split(&y);
            if (p.plain && q.plain) {
                M4 w[4];
                blend_job_t j[4];
                for (int k = 0; k < 4; k++) { j[k].a = &p; j[k].b = &q; j[k].t = o->t; j[k].out = &w[k]; }
                blend4(j);
                r = affine(&w[0]);
            } else r = lerpm(&x, &y, t);
        }
        r = mulm(&r, root);
        for (int k = 0; k < 4; k++) r.r[k] = _mm_blend_ps(r.r[k], b.r[k], 8);
        if (!finite4(&r)) r = b;
        stm(out + 64u * i, &r);
    }
    S.st.joints += o->n - 1u;
    return 1;
}

/* the drawn matrix of a joint of an object that is already resolved; 0 = nothing there */
static int drawn_joint(uint32_t node, int32_t joint, const obj_t* o, M4* m)
{
    const uint32_t ea = o && o->active ? o->block : game_matrices(node);
    if (!gok(ea)) return 0;
    *m = ldm(vm_base + ea + 64u * (uint32_t)(joint + 1));
    return finite4(m);
}

static void resolve(obj_t* o, int depth)
{
    if (o->resolved == S.frame) return;
    o->resolved = S.frame;
    o->active = 0;
    if (o->tier == NO_TIER) return;
    const int still = !o->easing && !(o->have && o->t < 1.0f && (o->moved || (o->n > 1 && o->joints_moved)));   /* by itself: the game's */
    M4 root = o->l;
    if (o->attached) {
        obj_t* p = depth < 8 ? look(o->parent, 0, depth) : NULL;
        if (p) {
            if (p->updated != S.frame) drive(p);
            resolve(p, depth + 1);
        }
        if (still && o->tier == WC_EVERY_FRAME && !(p && p->active)) return;
        M4 at;
        if (!drawn_joint(o->parent, o->joint, p, &at)) return;
        at = affine(&at);
        const M4 l = affine(&o->l);
        root = mulm(&l, &at);
        S.st.attached++;
    } else if (still) {
        return;
    }
    for (int k = 0; k < 4; k++) root.r[k] = _mm_blend_ps(root.r[k], o->w1.r[k], 8);
    if (!finite4(&root)) return;
    if (o->skinned) {
        skinned_joints(o);
    } else {
        const M4 w = affine(&root);
        if (o->n > 1 && !parts(o, &w)) return;
        stm(vm_base + o->block, &root);
    }
    o->active = 1;
    S.st.moved++;
    flip_node(o);
    for (int k = 0; k < MAX_INST; k++) flip_inst(o, k);
    flip_listed(o);
}

/* one object by itself: seen for the first time in this frame, or a parent nobody draws */
static void drive(obj_t* o)
{
    if (follow(o)) {
        blend_job_t j[4];
        M4 w[4];
        for (int k = 0; k < 4; k++) { j[k].a = &o->s0; j[k].b = &o->s1; j[k].t = o->t; j[k].out = &w[k]; }
        blend4(j);
        o->l = w[0];
    }
    ease(o);
}

/* ---- the walk ---------------------------------------------------------------------------------------------------------- */
static void give_back_instances(void)
{
    for (uint32_t i = 0; i < s_inst_flips; i++) {
        const uint32_t inst = s_inst_flip[i].inst, node = s_inst_flip[i].node;
        if (R32(inst + 0x1Cu) != s_inst_flip[i].ea || R32(inst + 0x50u) != node) continue;   /* gone meanwhile */
        const uint32_t ea = R32(node + 0xF8u);
        W32(inst + 0x1Cu, ea);
        if (gok(ea)) carry(inst, ea, R32(node + 0xFCu));
    }
    s_inst_flips = 0;
}
static void give_back_listed(void)
{
    for (uint32_t i = 0; i < s_list_flips; i++) {
        const uint32_t list = s_list_flip[i].list, rec = s_list_flip[i].rec, ea = s_list_flip[i].ea;
        const uint32_t data = R32(list + 0x5Cu), n = R32(list + 0x60u);
        uint32_t at = s_list_flip[i].at;
        if (!gok(data) || n > LIST_MOST) continue;
        if (at >= n) at = 0;
        for (uint32_t k = 0; k < n; k++, at = at + 1u < n ? at + 1u : 0) {
            const uint32_t e = data + ENTRY * at;
            if (R32(e) == rec && R32(e + 8u) == ea) { W32(e + 8u, s_list_flip[i].node + 0xB0u); break; }
        }                                               /* (not there: it was taken out) */
    }
    s_list_flips = 0;
}
static void give_back_nodes(void)
{
    for (uint32_t i = 0; i < s_node_flips; i++)
        if (R32(s_node_flip[i].node + 0xF8u) == s_node_flip[i].ea) W32(s_node_flip[i].node + 0xF8u, s_node_flip[i].orig);
    s_node_flips = 0;
}

/* this instance shows the object; returns its place among them */
static int shown_by(obj_t* o, uint32_t inst)
{
    if (o->fields) { o->fields = 0; o->vtable = 0; o->updated = o->resolved = LONG_AGO; }   /* it has a model after all */
    int k = 0;
    while (k < MAX_INST && o->inst[k] != inst) k++;
    if (k < MAX_INST) return k;
    k = 0;
    while (k < MAX_INST - 1 && o->inst[k]) k++;         /* (a fifth one takes the last place: found again at its own cull) */
    o->inst[k] = inst;
    o->inst_at[k] = LONG_AGO;
    return k;
}
void pcb_touch(uint32_t inst)
{
    s_q[Q_ASKED]++;
    if (!S.window) { s_q[Q_NO_WINDOW]++; return; }
    if (inst == s_last_inst || !gok(inst)) { s_q[Q_SAME]++; return; }
    s_last_inst = inst;
    const uint32_t node = R32(inst + 0x50u);
    if (!gok(node)) { s_q[Q_NO_NODE]++; return; }
    obj_t* o = look(node, 0, 0);
    if (!o) { s_q[wc_serial(pcb_clock(node)) ? Q_EVERY : Q_UNKNOWN]++; return; }
    s_q[Q_FOLLOWED]++;
    const int k = shown_by(o, inst);
    if (o->updated != S.frame) drive(o);
    resolve(o, 0);
    if (o->active) flip_inst(o, k);
}

/* ---- 0. what the clock holds back ----------------------------------------------------------------------------------------
 * The jobs draw nearly all of it (on the crowd save the main thread's culls saw 3 such objects a frame): the crowd through the
 * records at instance + 0x7C.. (0x2EDD1C), placed things through a zone's lists. So the clock is asked for it, once a frame and
 * before the objects are compared: they all go through the same SIMD pass, and a cull that comes by later finds them done.
 * What hangs on a held object and has no update of its own (0x32771C moves it along with its parent) the clock does not know.
 * Its parent does. A child the clock holds back itself is on the clock's own list, so nothing comes twice. */
static uint32_t s_named;                                /* this frame; a ring in the game's lists ends here */
static void name_held(uint32_t node, int depth)
{
    if (++s_named > PCB_CAP) return;
    const uint32_t inst = instance_of(node);
    if (inst && R8(inst + 0x58u) == 2u && !(R8(inst + 0x59u) & 1u)) {   /* one that moves is in the jobs' records only while it is */
        s_q[Q_HIDDEN]++;                                                /* to be seen (0x3244AC): a hidden one costs nothing here */
    } else if (inst) {
        obj_t* o = look(node, 0, 0);
        if (o) shown_by(o, inst);
        s_q[depth ? Q_HUNG : Q_HELD]++;
    } else if (!depth) s_q[Q_BARE]++;
    if (depth == 8 || !entity(node)) return;
    uint32_t c = R32(node + 0x110u);
    for (int i = 0; i < 256 && gok(c) && R32(c + 0x1Cu) == node; i++, c = R32(c + 0x20u))
        if (R8(c + 0x64u) && !held_back(c)) name_held(c, depth + 1);
}
static void name_all(void)
{
    static uint32_t keys[PCB_CAP];
    const uint32_t n = wc_objects(keys, PCB_CAP, 1);
    s_named = 0;
    for (uint32_t i = 0; i < n; i++) name_held(keys[i], 0);
}

/* The instance is destroyed: its memory goes back to the heap and nobody may write to it any more. Everything here asks for
 * its + 0x50 first. Any thread. */
void pcb_forget(uint32_t inst)
{
    if (!S.on || !gok(inst)) return;
    const uint32_t node = R32(inst + 0x50u);
    if (ours(R32(inst + 0x1Cu))) {
        const uint32_t ea = gok(node) ? R32(node + 0xF8u) : 0;
        W32(inst + 0x1Cu, gok(ea) && !ours(ea) ? ea : 0);
    }
    W32(inst + 0x50u, 0);
}

void pcb_walk_begin(float dt)
{
    if (!S.on) return;
    give_back_nodes();                                  /* (none, unless a walk was left early) */
    give_back_instances();
    give_back_listed();
    S.window = 0;
    S.frame++;
    S.clocked = wc_on();
    if (!S.clocked) return;
    if (!tables()) return;
    S.dt = dt > 0.0f ? (dt < 0.25f ? dt : 0.25f) : 0.0f;
    { const uint32_t u = R32(0x00A2C500u); memcpy(&S.real, &u, 4); }        /* the same before the game's speed */
    if (!(S.real > 0.0f && S.real < 0.25f)) S.real = S.dt;
    S.st.frames++;
    if (s_fill > PCB_CHUNK - PCB_CHUNK / 4u && !S.full) {   /* the next chunk before it is needed */
        const uint32_t used = s_fill;
        if (!chunk_new()) { s_fill = used; S.full = 1; }
    }
    name_all();
    uint32_t n = 0;
    for (uint32_t i = 0; i < s_live_n;) {
        obj_t* o = &s_obj[s_live[i]];
        /* updated every frame from now on: nobody names it any more, but its offset (or its parent's) is still on its way out */
        if (o->tier == WC_EVERY_FRAME && (o->easing || o->active) && o->touched != S.frame && keep_instances(o)) o->touched = S.frame;
        const uint32_t idle = S.frame - o->touched;
        if (idle > DROP_FRAMES || (idle > KEEP_FRAMES && o->tier == WC_EVERY_FRAME)) { drop(o); continue; }   /* the last one moved here */
        if (idle > KEEP_FRAMES) { restart(o); o->active = 0; }
        else if (follow(o)) {
            s_jobs[n].a = &o->s0; s_jobs[n].b = &o->s1; s_jobs[n].t = o->t; s_jobs[n].out = &o->l;
            n++;
        }
        i++;
    }
    if (n) blend_all(s_jobs, n);
    for (uint32_t i = 0; i < s_live_n; i++) { obj_t* o = &s_obj[s_live[i]]; if (o->updated == S.frame) ease(o); }
    S.window = 1;
    s_last_inst = 0;
    const uint32_t known = s_live_n;                    /* parents found on the way are appended and do themselves */
    for (uint32_t i = 0; i < known; i++) { obj_t* o = &s_obj[s_live[i]]; if (o->updated == S.frame) resolve(o, 0); }
}
void pcb_walk_end(void)
{
    if (!S.window) return;
    give_back_nodes();
    S.window = 0;
}

int pcb_drawn_matrix(uint32_t node, int32_t joint, float m[4][4])
{
    const obj_t* o = S.on && S.clocked && gok(node) ? find(node) : NULL;
    if (!o || !o->active || joint < -1 || (uint32_t)(joint + 1) >= o->n) return 0;
    const M4 d = ldm(vm_base + o->block + 64u * (uint32_t)(joint + 1));
    for (int i = 0; i < 4; i++) _mm_storeu_ps(m[i], d.r[i]);
    return 1;
}
int pcb_explain(uint32_t node, float* share, uint32_t* left)
{
    *share = 1.0f; *left = 0;
    if (!S.on || !S.clocked) return PCB_SAY_OFF;
    if (!gok(node)) return PCB_SAY_NO_PLACE;
    const obj_t* o = find(node);
    if (!o || S.frame - o->updated > 1u) {
        if (!held_back(pcb_clock(node))) return PCB_SAY_EVERY;
        const uint32_t inst = instance_of(node);
        return !inst ? PCB_SAY_BARE : R8(inst + 0x58u) == 2u && !(R8(inst + 0x59u) & 1u) ? PCB_SAY_HIDDEN : PCB_SAY_NOT_SEEN;
    }
    if (o->tier == NO_TIER) return PCB_SAY_NO_PLACE;
    if (o->tier == WC_EVERY_FRAME && !o->attached) return PCB_SAY_EVERY;
    if ((int32_t)(o->live_until - S.frame) > 0) { *left = o->live_until - S.frame; return PCB_SAY_LIVE; }
    if (o->active || (o->skinned && o->have && (o->moved || o->joints_moved))) { *share = o->t; return PCB_SAY_BLENDED; }
    if (o->tier == WC_EVERY_FRAME) return PCB_SAY_EVERY;
    return o->have ? PCB_SAY_STILL : PCB_SAY_FIRST;
}
int pcb_on(void) { return S.on; }
int pcb_skin(uint32_t node, pcb_skin_t* out)
{
    S.asked = S.frame;
    const obj_t* o = S.on && S.clocked && gok(node) ? find(node) : NULL;
    if (!o || !o->skinned || o->updated != S.frame || o->tier == NO_TIER) return 0;
    out->t = o->have && o->joints_moved ? o->t : 1.0f;
    float p[4];
    _mm_storeu_ps(p, o->easing ? o->off_p : _mm_setzero_ps());
    memcpy(out->move, p, 12);
    out->serial = o->serial;
    return 1;
}
void pcb_stats(pcb_stats_t* out) { *out = S.st; }

/* ---- the game's side ------------------------------------------------------------------------------------------------- */
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/pc_skin.h"
#include "../../include/ps3emu/pc_stats.h"

void inf2_rthread_fence(ppu_context* c);
int inf2_rthread_overlap(void);
unsigned long long ps3_ms_now(void);

static ppu_hook_fn s_was_walk, s_was_cull, s_was_part, s_was_gone, s_was_box, s_was_angle, s_was_world, s_was_place, s_was_list;
static int s_log_s = 30;
static inline void go_on(ppu_hook_fn was, ppu_context* c, ppu_hook_body body) { if (was) was(c, body); else ppu_hook_call(c, body); }

/* pc_stats.h: once per walk of the scene */
static uint64_t *s_st_followed, *s_st_blended, *s_st_parent;
static void stats_frame(void)
{
    static uint64_t moved, attached;
    if (!s_st_followed) return;
    pc_stat_set(s_st_followed, s_live_n);
    pc_stat_add(s_st_blended, S.st.moved - moved); pc_stat_add(s_st_parent, S.st.attached - attached);
    moved = S.st.moved; attached = S.st.attached;
}
static void log_line(void)
{
    static unsigned long long next;
    static pcb_stats_t was;
    if (s_log_s <= 0 || (S.frame & 63u)) return;
    const unsigned long long now = ps3_ms_now();
    if (!next) { next = now + 1000ull * (unsigned)s_log_s; return; }
    if (now < next) return;
    next = now + 1000ull * (unsigned)s_log_s;
    const double f = (double)(S.st.frames - was.frames);
    if (f > 0)
        fprintf(stderr, "[pcblend] a drawn frame: %u followed, %.1f blended (%.1f on a parent), %.0f joints; since the last line %llu new, "
                "%llu first states, %llu teleports, %llu eased, %llu not followed (no room)\n", s_live_n, (double)(S.st.moved - was.moved) / f,
                (double)(S.st.attached - was.attached) / f, (double)(S.st.joints - was.joints) / f, (unsigned long long)(S.st.tracked - was.tracked),
                (unsigned long long)(S.st.snaps - was.snaps), (unsigned long long)(S.st.teleports - was.teleports),
                (unsigned long long)(S.st.eased - was.eased), (unsigned long long)(S.st.lost - was.lost));
    if (f > 0)
        fprintf(stderr, "[pcblend] draws looked at, a frame: %.1f asked, %.1f outside the walk, %.1f again, %.1f without an object, %.1f not on the clock, "
                "%.1f updated every frame, %.1f followed\n", (double)s_q[Q_ASKED] / f, (double)s_q[Q_NO_WINDOW] / f, (double)s_q[Q_SAME] / f,
                (double)s_q[Q_NO_NODE] / f, (double)s_q[Q_UNKNOWN] / f, (double)s_q[Q_EVERY] / f, (double)s_q[Q_FOLLOWED] / f);
    if (f > 0)
        fprintf(stderr, "[pcblend] the clock holds back, a frame: %.1f drawn objects with %.1f more that hang on them, %.1f hidden, %.1f without a draw instance; "
                "%.1f entries of the zones' lists shown blended\n", (double)s_q[Q_HELD] / f, (double)s_q[Q_HUNG] / f, (double)s_q[Q_HIDDEN] / f, (double)s_q[Q_BARE] / f,
                (double)(S.st.listed - was.listed) / f);
    memset(s_q, 0, sizeof s_q);
    was = S.st;
}

/* 0x2E7BEC the scene walk (r3 world) */
static void hook_walk(ppu_context* c, ppu_hook_body body)
{
    const int mine = c->thread_id == 1;
    if (mine) {
        if (inf2_rthread_overlap()) inf2_rthread_fence(c);            /* the last frame's drawing still reads the blocks */
        const uint32_t u = R32(0x00A2C508u);                          /* the game clock's frame length, seconds */
        float dt;
        memcpy(&dt, &u, 4);
        pcb_walk_begin(dt);
        pc_skin_walk();
    }
    go_on(s_was_walk, c, body);
    if (mine) { pcb_walk_end(); stats_frame(); log_line(); }
}
/* 0x139460 an object's cull, 0x183ABC one of its parts handed on (r3 the draw instance): both before anything reads it */
static void hook_cull(ppu_context* c, ppu_hook_body body) { if (c->thread_id == 1) pcb_touch((uint32_t)c->gpr[3]); go_on(s_was_cull, c, body); }
static void hook_part(ppu_context* c, ppu_hook_body body) { if (c->thread_id == 1) pcb_touch((uint32_t)c->gpr[3]); go_on(s_was_part, c, body); }

/* 0x138288 the draw instance's destructor (r3) */
static void hook_gone(ppu_context* c, ppu_hook_body body) { pcb_forget((uint32_t)c->gpr[3]); go_on(s_was_gone, c, body); }   /* (before: it frees) */

/* An instance's head on the guest stack with the game's own matrices in it, for a function that must not see ours. It
 * reads +0x1C, +0x30 and +0x50 of the instance only. */
static void with_game_matrices(ppu_hook_fn was, ppu_context* c, ppu_hook_body body, int reg)
{
    const uint32_t inst = (uint32_t)c->gpr[reg];
    if (!S.on || !gok(inst) || !ours(R32(inst + 0x1Cu))) { go_on(was, c, body); return; }
    const uint32_t node = R32(inst + 0x50u), ea = gok(node) ? game_matrices(node) : 0;
    if (!gok(ea)) { go_on(was, c, body); return; }
    const uint64_t r1 = c->gpr[1];
    const uint32_t sp = ((uint32_t)r1 - 0x100u) & ~0xFu, copy = sp + 0x80u;
    memcpy(vm_base + copy, vm_base + inst, 0x60);
    W32(copy + 0x1Cu, ea);
    W32(sp, 0); W32(sp + 4u, (uint32_t)r1);                            /* the back chain */
    c->gpr[1] = sp;
    c->gpr[reg] = copy;
    go_on(was, c, body);
    c->gpr[1] = r1;
}
/* 0x66BDDC a part's box in the world (r3 out, r4 instance, r5 part): the game keeps it as the object's bounds */
static void hook_box(ppu_context* c, ppu_hook_body body) { with_game_matrices(s_was_box, c, body, 4); }
/* 0x46AC58 a part's height above its node (r3 instance, r4 part), against node+0xB0: both sides the game's */
static void hook_angle(ppu_context* c, ppu_hook_body body) { with_game_matrices(s_was_angle, c, body, 3); }

/* Nodes without a draw instance (an effect's, a light's helper) are asked for their place in the walk. On a parent the
 * pointer covers it; a free one that is not updated every frame is followed from the first question on. */
static const obj_t* helper(const ppu_context* c, uint32_t node)
{
    if (!S.window || c->thread_id != 1 || !gok(node)) return NULL;
    obj_t* o = find(node);
    if (!o) {
        if (!held_back(pcb_clock(node))) return NULL;    /* (on a parent: the pointer covers it) */
        if (!plain_node(node) || !gok(R32(node + 0x14u))) return NULL;
        const uint32_t ea = R32(node + 0xF8u);
        const int kept = (ea == node + 0xB0u && R32(node + 0xFCu) == 1u) || (gok(ea) && instance_of(node));
        o = look(node, !kept, 0);
        if (!o) return NULL;
    } else look(node, 0, 0);                            /* (still wanted) */
    if (o->updated != S.frame) drive(o);
    resolve(o, 0);
    return o->active ? o : NULL;
}
/* 0x4AB55C the node's world matrix, made now (r3 out, r4 node) */
static void hook_world(ppu_context* c, ppu_hook_body body)
{
    const uint32_t out = (uint32_t)c->gpr[3], node = (uint32_t)c->gpr[4];
    const obj_t* o = __builtin_expect(S.window, 0) ? helper(c, node) : NULL;
    go_on(s_was_world, c, body);
    if (o) memcpy(vm_base + out, vm_base + o->block, 64);
}
/* 0x4AAF28 the node's place (r3 node) -> v2: its pivot, not its origin */
static void hook_place(ppu_context* c, ppu_hook_body body)
{
    const uint32_t node = (uint32_t)c->gpr[3];
    const obj_t* o = __builtin_expect(S.window, 0) ? helper(c, node) : NULL;
    go_on(s_was_place, c, body);
    if (o) {
        const uint32_t pivot = R32(node + 0x14u);
        if (!gok(pivot)) return;
        const M4 m = ldm(vm_base + o->block);
        const V p = _mm_add_ps(turnv(&m, ldv(vm_base + pivot + 0x70u)), m.r[3]);
        stv(&c->vr[2], _mm_blend_ps(p, ldv(&c->vr[2]), 8));
    }
}
/* 0x2EC214 (r3 list, r4 the registration -> node): a thing's entries go on its zone's flat list */
static void hook_list(ppu_context* c, ppu_hook_body body)
{
    const uint32_t list = (uint32_t)c->gpr[3], rec = (uint32_t)c->gpr[4];
    const int known = c->thread_id == 1 && gok(list) && gok(rec);
    const uint32_t n = known ? R32(list + 0x60u) : 0;
    go_on(s_was_list, c, body);
    if (known) put_on_list(R32(rec), n);
}

void pcb_install(void)
{
    if (S.installed) return;
    S.installed = 1;
    const char* e = getenv("PS3_PC_BLEND");
    const char* l = getenv("PS3_PC_BLEND_LOG");
    if (l && *l) s_log_s = atoi(l);
    static const char* const kWhat = "moving things are drawn between their last two updates";
    pc_switch_add("PS3_PC_BLEND", "Smoothing", kWhat, !(e && *e && atoi(e) == 0), NULL);
    if (e && *e && atoi(e) == 0) { fprintf(stderr, "[pcblend] PS3_PC_BLEND=0: objects are drawn where their last update left them\n"); return; }
    static const struct { uint32_t at; ppu_hook_fn fn; ppu_hook_fn* was; int needed; const char* what; } H[] = {
        {0x002E7BECu, hook_walk, &s_was_walk, 1, "the scene walk"},       {0x00139460u, hook_cull, &s_was_cull, 1, "an object's cull"},
        {0x00183ABCu, hook_part, &s_was_part, 1, "a part handed on"},     {0x0066BDDCu, hook_box, &s_was_box, 1, "a part's box"},
        {0x00138288u, hook_gone, &s_was_gone, 1, "an instance's end"},
        {0x0046AC58u, hook_angle, &s_was_angle, 0, "a part's height"},    {0x004AB55Cu, hook_world, &s_was_world, 0, "a helper's matrix"},
        {0x004AAF28u, hook_place, &s_was_place, 0, "a node's place"},     {0x002EC214u, hook_list, &s_was_list, 0, "the jobs' lists"},
    };
    const int n = (int)(sizeof H / sizeof H[0]);
    for (int i = 0; i < n; i++)
        if (H[i].needed && !ppu_hook_exists(H[i].at)) {
            fprintf(stderr, "[pcblend] this lift has no hook slot 0x%08X (%s): off\n", H[i].at, H[i].what);
            return;
        }
    int missing = 0;
    for (int i = 0; i < n; i++) {
        if (!ppu_hook_exists(H[i].at)) { fprintf(stderr, "[pcblend] no hook slot 0x%08X (%s): not covered\n", H[i].at, H[i].what); missing++; continue; }
        *H[i].was = ppu_hook_get(H[i].at);
        ppu_hook_set(H[i].at, H[i].fn);
    }
    s_st_followed = pc_stat_slot("Smoothing", "objects followed", "objects whose last two places are kept", PC_STAT_LEVEL);
    s_st_blended = pc_stat_slot("Smoothing", "objects blended", "objects drawn between two updates in this frame", PC_STAT_COUNT);
    s_st_parent = pc_stat_slot("Smoothing", "blended on a parent", "objects smoothed together with what they hang on", PC_STAT_COUNT);
    S.on = 1;
    fprintf(stderr, "[pcblend] on: objects updated below the screen's rate are drawn between their last two states%s\n", missing ? " (some readers not covered, above)" : "");
}
