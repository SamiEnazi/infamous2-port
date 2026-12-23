/* pc_occluder_need.h -- can an occluder gather (job 212) find anything? (pc/gpu, track R2b; PS3_PC_LIGHT_JOBS)
 *
 * The game kicks one job 212 per scene cell and view volume, sixty a frame, always. Two in three find no occluder in the
 * volume and write nothing. The answer is most often in the first few boxes of the cell's item list, so the kick looks at
 * them first. 0 = the job would write no record: do not kick it. 1 = it might, or the look would take too long.
 *
 * The same boxes, volumes and byte code as the job (libs/spurs/native_jobs/job212.c), with a margin on every test:
 * a skip is never wrong, a kick may be for nothing. Anything unknown, odd or not finite: 1.
 * Test: libs/video/tests/test_pc_occluder_need.c (the job's own code is the judge). */
#ifndef PC_OCCLUDER_NEED_H
#define PC_OCCLUDER_NEED_H
#include <math.h>
#include <stdint.h>
#include <string.h>

#define PON_BOXES 24            /* boxes looked at before the job is started anyway */
#define PON_LISTS 16            /* lists read, and waiting */

typedef const uint8_t* (*pon_read)(void* user, uint32_t ea, uint32_t size);      /* NULL = not readable */
typedef struct { float r[3][3], t[3]; } pon_m;                                  /* p' = x r0 + y r1 + z r2 + t */
typedef struct {
    uint32_t kind; int nplanes;
    float pl[4][4], eye[3], radius;
    pon_m m2;
    int boxes, lists;
} pon_vol;

static inline uint32_t pon_u32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline uint32_t pon_u16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
static inline float pon_f(const uint8_t* p) { const uint32_t v = pon_u32(p); float f; memcpy(&f, &v, 4); return f; }

/* centre and half size through m; the half size takes the rounding of either side with it */
static inline void pon_move(const float c[3], const float e[3], const pon_m* m, float oc[3], float oe[3])
{
    for (int k = 0; k < 3; k++) {
        float cc = m->t[k], ee = 0.0f, mag = fabsf(m->t[k]);
        for (int a = 0; a < 3; a++) { const float w = fabsf(m->r[a][k]); cc += c[a] * m->r[a][k]; ee += e[a] * w; mag += fabsf(c[a]) * w; }
        oc[k] = cc; oe[k] = ee + 0.01f + 1e-5f * (mag + ee);
    }
}
/* 0 = wholly behind one of the volume's first planes (every way through the job's plane tree starts with those four) */
static inline int pon_planes(const pon_vol* v, const float c[3], const float e[3])
{
    for (int i = 0; i < v->nplanes; i++) {
        const float* p = v->pl[i];
        float s = 0.0f, mag = fabsf(p[3]);
        for (int k = 0; k < 3; k++) { const float n = fabsf(p[k]); s += c[k] * p[k] + e[k] * n; mag += (fabsf(c[k]) + e[k]) * n; }
        if (s + 1e-5f * mag < p[3]) return 0;
    }
    return 1;
}
static inline int pon_hit(pon_vol* v, const uint8_t* b, const pon_m* m)
{
    v->boxes++;
    const uint32_t sc = b[0] & 63u, se = b[4] & 63u;
    float c[3], e[3], wc[3], we[3];
    for (int k = 0; k < 3; k++) {
        c[k] = sc > 31u ? 0.0f : (float)(int32_t)((uint32_t)(int32_t)(int8_t)b[1 + k] << sc);
        e[k] = se > 31u ? 0.0f : (float)(int32_t)((uint32_t)b[5 + k] << se);
        if (e[k] < 0.0f) return 1;                                          /* a shift past the sign: the job's business */
    }
    pon_move(c, e, m, wc, we);
    if (v->kind == 3u) {
        float d2 = 0.0f, mag = 0.0f;
        for (int k = 0; k < 3; k++) {
            float d = fabsf(v->eye[k] - wc[k]) - we[k];
            if (d < 0.0f) d = 0.0f;
            d2 += d * d; mag += d * (fabsf(v->eye[k]) + fabsf(wc[k]));
        }
        return !(d2 * 0.9999f - 1e-5f * mag > v->radius * v->radius);
    }
    if (pon_planes(v, wc, we)) return 1;
    if (v->kind != 2u) return 0;
    float c2[3], e2[3];
    pon_move(wc, we, &v->m2, c2, e2);
    return pon_planes(v, c2, e2);
}

/* head: the job's header (0xA0 bytes), planes: its planes (32 bytes each), items: `size` bytes of byte code */
static inline int pc_occluder_need(const uint8_t* head, const uint8_t* planes, const uint8_t* items, uint32_t size, pon_read rd, void* user)
{
    static const uint8_t len[21] = { 0, 12, 16, 12, 16, 24, 24, 8, 8, 4, 24, 72, 20, 28, 28, 12, 8, 16, 8, 24, 8 };
    pon_vol v;
    memset(&v, 0, sizeof v);
    v.kind = pon_u32(head + 0x70);
    const uint32_t np = pon_u32(head + 0x74);
    if (v.kind > 3u || np > 64u || (!np && v.kind != 3u)) return 1;
    if (v.kind == 3u) {
        for (int k = 0; k < 3; k++) v.eye[k] = pon_f(head + 4 * k);
        v.radius = pon_f(head + 0x88);
        if (!(v.radius >= 0.0f)) return 1;
    } else {
        uint32_t p = 0;
        for (int i = 0; i < 4; i++) {
            for (int k = 0; k < 4; k++) v.pl[v.nplanes][k] = pon_f(planes + 32u * p + 4 * k);
            v.nplanes++;
            const uint32_t in = pon_u32(planes + 32u * p + 20);
            if (in >= np || p + in >= np) return 1;
            if (!in) break;
            p += in;
        }
        for (int a = 0; a < 3; a++) for (int k = 0; k < 3; k++) v.m2.r[a][k] = pon_f(head + 0x20 + 16 * a + 4 * k);
        for (int k = 0; k < 3; k++) v.m2.t[k] = pon_f(head + 0x50 + 4 * k);
    }
    struct { pon_m m; uint32_t ea, size; } st[PON_LISTS], cur;
    int n = 0;
    memset(&cur, 0, sizeof cur);
    cur.m.r[0][0] = cur.m.r[1][1] = cur.m.r[2][2] = 1.0f;
    const uint8_t* p = items;
    cur.size = size;
    for (;;) {
        for (uint32_t o = 0; o < cur.size; ) {
            if (o + 4u > cur.size) return 1;
            const uint8_t* c = p + o;
            const uint32_t op = c[0];
            if (op > 20u || o + (op ? len[op] : 4u) > cur.size) return 1;
            if (v.boxes >= PON_BOXES) return 1;
            uint32_t ea = 0, bytes = 0;
            const pon_m* m = &cur.m;
            pon_m w;
            switch (op) {
            case 0:
                if (!pon_u16(c + 2)) return 1;
                o += pon_u16(c + 2);
                continue;
            case 1:
                o += 12u;
                if (!pon_hit(&v, c + 4, m)) o += pon_u16(c + 2);
                continue;
            case 2:
                bytes = pon_u16(c + 2);
                if (bytes && !pon_hit(&v, c + 4, m)) bytes = 0;
                ea = pon_u32(c + 12);
                break;
            case 8: return 1;                                               /* an occluder's mesh */
            case 11:
                bytes = pon_u16(c + 2);
                if (!bytes) break;
                for (int a = 0; a < 4; a++) for (int k = 0; k < 3; k++) {
                    float s = a == 3 ? cur.m.t[k] : 0.0f;
                    for (int b = 0; b < 3; b++) s += pon_f(c + 16 + 12 * a + 4 * b) * cur.m.r[b][k];
                    if (a == 3) w.t[k] = s; else w.r[a][k] = s;
                }
                if (c[1] && !pon_hit(&v, c + 64, &w)) { bytes = 0; break; }
                ea = pon_u32(c + 4); m = &w;
                break;
            case 15: ea = pon_u32(c + 8); bytes = ea ? 512u : 0u; break;
            case 16: ea = pon_u32(c + 4); bytes = pon_u16(c + 2); break;
            case 18: ea = pon_u32(c + 4); bytes = ea ? (uint32_t)c[3] * c[1] + 8u : 0u; break;
            case 19: return 1;                                              /* near or far list by distance: the job's */
            case 20:
                if (v.kind == 2u) { ea = pon_u32(c + 4); bytes = pon_u16(c + 2); }
                break;
            default: break;                                                 /* the other jobs' items */
            }
            if (bytes) {
                if (n >= PON_LISTS) return 1;
                st[n].m = *m; st[n].ea = ea; st[n].size = bytes; n++;
            }
            o += len[op];
        }
        if (!n) return 0;
        cur = st[--n];
        if (++v.lists > PON_LISTS || !(p = rd(user, cur.ea, cur.size))) return 1;
    }
}
#endif
