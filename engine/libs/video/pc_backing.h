/* pc_backing.h -- flat walls with another part of the same object right in front of them (GitHub issue 210).
 *
 * The game's models lay thin parts on flat walls: a freight car's ribbed door stands 1.3 units (1.3 cm) in front of the
 * car's wall, a sheet of two triangles. The depth buffer tells them apart as long as the car is near: its steps grow with
 * the square of the distance, 0.2 units at 6,000, where the PS3 goes over to the car's simpler model, 0.6 at 10,000 and 1.4
 * at 15,000, where our longer detail distances still draw the door. There, the rounding of the two positions (1 to 3 steps
 * each) puts the wall in front of the door in some pictures: the wall flickers, with the game's own drawing too.
 *
 * So such a wall lies PC_BACKING_STEPS depth steps farther away than it is, from PC_BACKING_FROM units on: nothing moves
 * on the screen, only the depth (2.4 units at 10,000). Nearer than that nothing changes.
 *
 * What counts as one (pc_backing_of): an entry of few triangles, flat along one axis of the object. Then the triangles of the
 * other entries of the same object and place count that turn the same way (the others show the camera their back and are not
 * drawn), as far as they lie within 8 units of the wall and over it: together they must cover 3 tenths of it on the one side,
 * and there must be nothing in its own plane or on the other side: a picture hung on a wall has the wall BEHIND it and would
 * sink into it, so it stays where it is. The camera must be on the covered side.
 *
 * Pictures on walls (graffiti, signs, dirt) are see-through sheets 0.2 to 1.6 units in front of what they are on, and there the
 * game helps itself: their classes hold a depth offset (+0x20: -2e-7 in all 32 of them) that 0x300ED8 puts into the view's matrix,
 * clip z += offset * clip w. That is 1.7 depth steps nearer: enough on the PS3, which had the simpler model from 6,000 units on; at
 * 9,000 a corner of the sheet 0.2 in front was left with as little as 0.2 steps, less than the card's own rounding, and pieces of
 * the picture were missing until the camera moved. So job 204 draws them PC_BACKING_PICTURE steps nearer still (2 units at 10,000).
 * The city draws no see-through things.
 *
 * Used by job 204 (native_jobs/job204.c: it moves the object's matrix) and the city (pc_city_src.c, pc_city_cull.c: a depth
 * bias). PS3_PC_BACKING=0 turns both off. No part of this writes anything; all numbers read are the game's, big endian. */
#ifndef PC_BACKING_H
#define PC_BACKING_H
#include <stdint.h>
#include <string.h>

#define PC_BACKING_STEPS 4.0f           /* depth steps (2^-24, the 32-bit float depth's just below 1) */
#define PC_BACKING_FROM  4000.0f        /* units from the camera: 1.3 units are 13 steps there */
#define PC_BACKING_TRIS  8u             /* more triangles: not a plain wall */
#define PC_BACKING_VERTS 8192u          /* a part of more vertices is not looked into: then the wall stays */
#define PC_BACKING_NEAR  0.2f           /* nearer than this the two lie in one plane: the game's own order counts */
#define PC_BACKING_GAP   8.0f           /* farther off: no danger at any distance the detail reaches */
#define PC_BACKING_LOOK  16u            /* entries before and after it that are looked at (a model's parts stand together) */
#define PC_BACKING_PICTURE 3.0f         /* depth steps a picture on a wall comes nearer, besides the game's own */
/* The depth is 1 - near / w (near: 10): a step at w is w * w / (near * 2^24) units, so n steps are the factor
 * 1 + n * w / (near * 2^24) on everything seen from the camera */
#define PC_BACKING_PER_UNIT (PC_BACKING_STEPS / (10.0f * 16777216.0f))
#define PC_BACKING_CLASS 0xF0u          /* a drawing class's block (IN1 of job 204) stands so far behind its start */

#ifdef __cplusplus
extern "C"
#endif
uint32_t cellGcmResolveLocated(int local, uint32_t offset);     /* cellGcmSys.c */
typedef const uint8_t* (*pc_backing_get)(void* user, uint32_t ea, uint32_t size);       /* NULL = not there */

static inline uint32_t pb_r32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline uint32_t pb_r16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
static inline float pb_rf(const uint8_t* p) { const uint32_t v = pb_r32(p); float f; memcpy(&f, &v, 4); return f; }

/* c: the 0x3C bytes the drawing class of the block at block_ea would start with. It is one, and one of the pictures on walls: it
 * points at its block (+0x38), and its depth offset (+0x20) is the same number four times, a bit nearer to the camera */
static inline int pc_backing_is_picture(const uint8_t* c, uint32_t block_ea)
{
    const float o = pb_rf(c + 0x20);
    return pb_r32(c + 0x38) == block_ea && o < 0.0f && o > -1e-4f && !memcmp(c + 0x20, c + 0x24, 12);
}
/* what an object of it, that far from the camera (below 1e6), is made smaller by, seen from the camera */
static inline float pc_backing_picture_scale(float away) { return 1.0f - PC_BACKING_PICTURE / (10.0f * 16777216.0f) * away; }

/* a record's box in the object's own units: its numbers, scaled and moved as the object's matrix does it. The game's boxes are at
 * least one unit thick, half a unit on both sides of a flat part: those are flat here */
static inline int pb_box(const uint8_t* rec, float lo[3], float hi[3])
{
    const float s = pb_rf(rec + 0x34);
    if (!(s > 0.0f && s < 1e9f)) return 0;
    for (int k = 0; k < 3; k++) {
        const float o = pb_rf(rec + 0x28 + 4 * k);
        lo[k] = pb_rf(rec + 0x10 + 4 * k) * s + o; hi[k] = pb_rf(rec + 0x1C + 4 * k) * s + o;
        if (!(hi[k] >= lo[k] && lo[k] > -1e9f && hi[k] < 1e9f)) return 0;
        if (hi[k] - lo[k] < 1.02f) lo[k] = hi[k] = 0.5f * (lo[k] + hi[k]);
    }
    return 1;
}
/* a record's triangles in the object's own units */
struct pb_mesh { const uint8_t *v, *x; uint32_t nv, nt, type, size; float s, o[3]; };
static inline int pb_mesh_of(pc_backing_get get, void* user, const uint8_t* rec, struct pb_mesh* m)
{
    const uint32_t pf = pb_r32(rec + 0x4C), at = pb_r32(rec + 0x38), ix = pb_r32(rec + 0x44);
    m->type = pf == 0u || pf == 2u ? 2u : pf == 1u || pf == 3u ? pf : 0u; m->size = m->type == 2u ? 12u : 6u;
    m->nv = pb_r32(rec + 0x48); m->nt = pb_r16(rec + 4);
    if (!m->type || !m->nv || m->nv > PC_BACKING_VERTS || m->nt > 2u * PC_BACKING_VERTS) return 0;
    m->v = get(user, cellGcmResolveLocated(!(at >> 31), at & 0x7FFFFFFFu), m->nv * m->size);
    m->x = get(user, cellGcmResolveLocated(!(ix >> 31), ix & 0x7FFFFFFFu), 6u * m->nt);
    m->s = pb_rf(rec + 0x34);
    for (int k = 0; k < 3; k++) m->o[k] = pb_rf(rec + 0x28 + 4 * k);
    return m->v && m->x;
}
static inline float pb_half(uint32_t h)
{
    const uint32_t e = h >> 10 & 31u, m = h & 1023u, u = (h & 0x8000u) << 16 | (e ? (e + 112u) << 23 | m << 13 : 0u);
    float f; memcpy(&f, &u, 4); return f;
}
static inline int pb_tri(const struct pb_mesh* m, uint32_t t, float p[3][3])
{
    for (uint32_t q = 0; q < 3u; q++) {
        const uint32_t id = pb_r16(m->x + 6u * t + 2u * q);
        if (id >= m->nv) return 0;
        const uint8_t* const w = m->v + id * m->size;
        for (int c = 0; c < 3; c++) {
            const float f = m->type == 2u ? pb_rf(w + 4 * c) : m->type == 3u ? pb_half(pb_r16(w + 2 * c)) : (float)(int16_t)pb_r16(w + 2 * c) / 32767.0f;
            p[q][c] = f * m->s + m->o[c];
        }
    }
    return 1;
}
static inline float pb_turn(const float p[3][3], int u, int v) { return 0.5f * ((p[1][u] - p[0][u]) * (p[2][v] - p[0][v]) - (p[1][v] - p[0][v]) * (p[2][u] - p[0][u])); }

enum { PC_BACKING_PLUS = 1, PC_BACKING_MINUS = 2, PC_BACKING_TURN = 16 };   /* the covered side along the axis; + 4 * axis; + 16: its triangles turn the positive way */
/* The entry at e_ea of the object at h_ea: 0 = no such wall, else the side, the axis and which way it turns. */
static inline uint32_t pc_backing_of(pc_backing_get get, void* user, uint32_t h_ea, uint32_t e_ea)
{
    const uint8_t* const H = get(user, h_ea, 0x58);
    if (!H) return 0;
    const uint8_t* const M = get(user, pb_r32(H + 0x30), 8);
    const uint32_t et = pb_r32(H + 0x54), n = M ? pb_r32(M + 4) : 0u, i = (e_ea - et) >> 4;
    if (e_ea < et || ((e_ea - et) & 15u) || n > 65535u || i >= n) return 0;
    const uint32_t first = i > PC_BACKING_LOOK ? i - PC_BACKING_LOOK : 0u, last = n - i > PC_BACKING_LOOK ? i + PC_BACKING_LOOK + 1u : n;
    const uint8_t* const T = get(user, et + 16u * first, 16u * (last - first));
    if (!T) return 0;
    const uint8_t* const E = T + 16u * (i - first);
    const uint8_t* const rec = get(user, pb_r32(E + 4) & ~15u, 0x50);
    float lo[3], hi[3], p[3][3];
    if (!rec || !pb_r16(rec + 4) || pb_r16(rec + 4) > PC_BACKING_TRIS || !pb_box(rec, lo, hi)) return 0;
    int a = 0;
    for (int k = 1; k < 3; k++) if (hi[k] - lo[k] < hi[a] - lo[a]) a = k;
    const int u = (a + 1) % 3, v = (a + 2) % 3;
    if (hi[a] > lo[a] || hi[u] - lo[u] < 20.0f || hi[v] - lo[v] < 20.0f) return 0;
    struct pb_mesh m;
    if (!pb_mesh_of(get, user, rec, &m)) return 0;
    float at = 0.0f, turn = 0.0f, area = 0.0f;
    for (uint32_t t = 0; t < m.nt; t++) {
        if (!pb_tri(&m, t, p)) return 0;
        const float f = pb_turn((const float (*)[3])p, u, v);
        turn += f; area += f < 0.0f ? -f : f; at += (p[0][a] + p[1][a] + p[2][a]) / (float)(3u * m.nt);
    }
    if (!(area > 400.0f) || (turn < 0.0f ? -turn : turn) < 0.99f * area) return 0;          /* it shows both ways */
    float side[2] = { 0.0f, 0.0f };
    for (uint32_t k = first; k < last; k++) {
        const uint8_t* const O = T + 16u * (k - first);
        if (k == i || memcmp(O + 8, E + 8, 4) || (O[0] & 8u)) continue;          /* another place of the object, or hidden */
        const uint8_t* const r = get(user, pb_r32(O + 4) & ~15u, 0x50);
        float l[3], h[3];
        if (!r || !pb_r16(r + 4) || !pb_box(r, l, h) || l[a] - at > PC_BACKING_GAP || at - h[a] > PC_BACKING_GAP ||
            l[u] >= hi[u] || h[u] <= lo[u] || l[v] >= hi[v] || h[v] <= lo[v]) continue;
        if (!pb_mesh_of(get, user, r, &m)) return 0;
        for (uint32_t t = 0; t < m.nt; t++) {
            if (!pb_tri(&m, t, p)) return 0;
            const float d0 = p[0][a] - at, d1 = p[1][a] - at, d2 = p[2][a] - at, f = pb_turn((const float (*)[3])p, u, v);
            const float dl = d0 < d1 ? (d0 < d2 ? d0 : d2) : d1 < d2 ? d1 : d2, dh = d0 > d1 ? (d0 > d2 ? d0 : d2) : d1 > d2 ? d1 : d2;
            if (f * turn <= 0.0f || dl > PC_BACKING_GAP || dh < -PC_BACKING_GAP) continue;
            float bl[2] = { 1e9f, 1e9f }, bh[2] = { -1e9f, -1e9f };
            for (int q = 0; q < 3; q++) for (int c = 0; c < 2; c++) {
                const float w = p[q][c ? v : u];
                if (w < bl[c]) bl[c] = w;
                if (w > bh[c]) bh[c] = w;
            }
            const float ou = (bh[0] < hi[u] ? bh[0] : hi[u]) - (bl[0] > lo[u] ? bl[0] : lo[u]), ov = (bh[1] < hi[v] ? bh[1] : hi[v]) - (bl[1] > lo[v] ? bl[1] : lo[v]);
            if (ou <= 0.0f || ov <= 0.0f) continue;
            const float over = (f < 0.0f ? -f : f) * ou * ov / ((bh[0] - bl[0]) * (bh[1] - bl[1]));     /* about the part of it that lies over the wall */
            if (dl >= PC_BACKING_NEAR) side[0] += over;
            else if (dh <= -PC_BACKING_NEAR) side[1] += over;
            else { side[0] += over; side[1] += over; }          /* in its plane, or through it */
        }
    }
    const uint32_t s = (side[0] > 0.3f * area && side[1] < 0.02f * area) ? PC_BACKING_PLUS : (side[1] > 0.3f * area && side[0] < 0.02f * area) ? PC_BACKING_MINUS : 0u;
    return s ? s | (uint32_t)a << 2 | (turn > 0.0f ? PC_BACKING_TURN : 0u) : 0u;
}
#endif
