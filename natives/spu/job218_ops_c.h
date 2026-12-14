/* inFAMOUS 2: plain-C rewrites of job 218's graph-op handlers (the per-object skeletal animation job, image 218,
 * jobmod_ab654d30fd90_efe70). Game-derived. (native/spu, job 218 stage 2 step 2, 2026-12-10; work/maps/native-port-plan.md)
 *
 * Each op is written from what the SPU code computes, not instruction by instruction: the step's fields and the data
 * it points at are read once from the big-endian local store (L = 256 KB, LS addresses), the math runs in host floats
 * in the same order as the SPU's (its fma = a multiply then an add here, its reciprocal / rsqrt estimate + Newton
 * step = a divide / sqrt), the results are written back big-endian. So the output is the game's within a few units
 * in the last place, not bit for bit (natives-equivalent-not-bitexact). No local-store stack frame: the SPU code's
 * temporaries (the Euler list, the step's scratch quaternions) are C locals. The functions take only L and LS
 * addresses, so the native job runner (engine/libs/spurs/native_jobs/job218.c) can call them on its host buffer.
 * Returns the next step's LS address (as the handler's r3), 0 = declined before writing anything.
 *
 *   op 8 0x11330: Euler-angle channel curves. Header: +1 n (joints rebuilt), +2 m (extra source joints), +3 c (curves),
 *     +4 u16 total keys; +8 c x 8-byte curves {u16 dst index, u16 src index, u16 keys, s8 dst type, s8 src type};
 *     then the keys, 16 B {x, value, tangent in, tangent out}; then n + m s16 joints; end rounded to 4.
 *     1. every listed joint's local rotation (joint +0, 48-byte joints at word S+0x170), turned into the joint's
 *        reference frame when it has one (0x4BF8: byte map at word S+0x140, 0xFF / 0xFE = none, else 16-byte
 *        quaternion at word S+0x144 + 16 * byte: conj(ref) * q), to XYZ Euler angles (0x13218: atan2 / asin by the
 *        game's own rational and polynomial fits);
 *     2. each curve reads its source channel (0x11190: type 0-2 joint scale, 6-8 joint translation, 3-5 an Euler
 *        angle of step 1's list, 9-12 the float channels at word S+0x180, other = LS 0), finds the key segment
 *        holding it (keys before the first / after the last: the end values) and writes the cubic Bezier value
 *        (end tangents scaled by the segment's width) to its destination channel;
 *     3. the first n joints get their rotation back from the (changed) angles (0x13958: Rx Ry Rz rotation matrices
 *        by the game's sin / cos fits, their product, 0x13640 matrix -> quaternion), times the reference when there
 *        is one (ref * q). */
#ifndef JOB218_OPS_C_H
#define JOB218_OPS_C_H
#include <stdint.h>
#include <string.h>
#include <immintrin.h>

#define J2C_M 0x3FFFFu
#ifndef J2C_DBG
#define J2C_DBG(...) ((void)0)
#endif
static inline float j2c_fb(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint32_t j2c_bf(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline uint32_t j2c_rw(const uint8_t* L, uint32_t a)
{
    uint32_t w; memcpy(&w, L + (a & (J2C_M & ~3u)), 4); return __builtin_bswap32(w);
}
static inline void j2c_ww(uint8_t* L, uint32_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(L + (a & (J2C_M & ~3u)), &v, 4); }
static inline float j2c_rf(const uint8_t* L, uint32_t a) { return j2c_fb(j2c_rw(L, a)); }
static inline void j2c_wf(uint8_t* L, uint32_t a, float f) { j2c_ww(L, a, j2c_bf(f)); }
static inline uint32_t j2c_rh(const uint8_t* L, uint32_t a) { a &= J2C_M & ~1u; return (uint32_t)L[a] << 8 | L[a + 1]; }
static inline uint32_t j2c_rb(const uint8_t* L, uint32_t a) { return L[a & J2C_M]; }
static inline float j2c_sqrt(float x) { return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x))); }
static inline float j2c_abs(float x) { return j2c_fb(j2c_bf(x) & 0x7FFFFFFFu); }

typedef struct { float v[4]; } j2c_q;   /* x y z w */
static inline j2c_q j2c_rq(const uint8_t* L, uint32_t a)
{
    j2c_q q; a &= J2C_M & ~15u;
    for (int i = 0; i < 4; i++) q.v[i] = j2c_rf(L, a + 4u * (uint32_t)i);
    return q;
}
static inline void j2c_wq(uint8_t* L, uint32_t a, j2c_q q)
{
    a &= J2C_M & ~15u;
    for (int i = 0; i < 4; i++) j2c_wf(L, a + 4u * (uint32_t)i, q.v[i]);
}

/* c * q in the SPU's order: c*qw + qx*(c3, c2, -c1, -c0) + qy*(-c2, c3, c0, -c1) + qz*(c1, -c0, c3, -c2) */
static inline j2c_q j2c_qmul(j2c_q c, j2c_q q)
{
    const float x = q.v[0], y = q.v[1], z = q.v[2], w = q.v[3];
    const float c0 = c.v[0], c1 = c.v[1], c2 = c.v[2], c3 = c.v[3];
    j2c_q r;
    r.v[0] = ((c0 * w + x * c3) + y * -c2) + z * c1;
    r.v[1] = ((c1 * w + x * c2) + y * c3) + z * -c0;
    r.v[2] = ((c2 * w + x * -c1) + y * c0) + z * c3;
    r.v[3] = ((c3 * w + x * -c0) + y * -c1) + z * -c2;
    return r;
}

/* the job's reference rotation of a joint (0x4BF8): 1 and *ref when there is one */
static inline int j2c_ref(const uint8_t* L, uint32_t S, uint32_t joint, j2c_q* ref)
{
    const uint32_t P = j2c_rw(L, (S + 0x140u) & ~15u);
    if (!P) return 0;
    const uint32_t b = j2c_rb(L, P + joint);
    if (b == 0xFFu || b == 0xFEu) return 0;
    *ref = j2c_rq(L, j2c_rw(L, ((S + 0x140u) & ~15u) + 4u) + b * 16u);
    return 1;
}

/* atan(y / x) by 0x13218's fit: |t| > 1 -> +-pi/2 + atan(-1/t), then the
 * quadrant (x < 0: +-pi by the sign of y) */
static inline float j2c_atan2(float y, float x)
{
    float t = x != 0.0f ? y / x : (y != 0.0f ? j2c_fb((j2c_bf(y) ^ j2c_bf(x)) & 0x80000000u | 0x7F7FFFFFu) : 0.0f);
    float off = 0.0f;
    if (j2c_abs(t) > 1.0f) { off = j2c_fb(0x3FC90FDAu | (j2c_bf(t) & 0x80000000u)); t = -1.0f / t; }
    const float u = t * t, u2 = u * u, u4 = u2 * u2;
    const float p1 = (u * j2c_fb(0xBE117FC7u) + j2c_fb(0x3E4CBBE5u)) * u + j2c_fb(0xBEAAAA6Cu);
    const float p2 = (((u * j2c_fb(0x3B3BD74Au) + j2c_fb(0xBC846E02u)) * u + j2c_fb(0x3D2FC1FEu)) * u + j2c_fb(0xBD9A3174u)) * u +
                     j2c_fb(0x3DDA3D83u);
    float r = p1 * (u * t) + (t + off);
    r = p2 * (u4 * t) + r;
    if (x < 0.0f) r += y < 0.0f ? j2c_fb(0xC0490FDAu) : j2c_fb(0x40490FDAu);
    return r;
}

/* 0x13218, rotation order 0: XYZ Euler angles of a quaternion */
static inline void j2c_q2e(j2c_q q, float e[3])
{
    const float x = q.v[0], y = q.v[1], z = q.v[2], w = q.v[3];
    const float xx = x * x, yy = y * y, zz = z * z, ww = w * w;
    const float A = ((xx + -yy) + -zz) + ww;
    const float B = ((-xx + -yy) + zz) + ww;
    const float s = x * -z + w * y, s2 = s + s;
    const float C = y * x + w * z, C2 = C + C;
    const float D = z * y + w * x, D2 = D + D;
    /* asin(s2): |s2| > 0.5 -> pi/2 - 2 asin(sqrt((1 - |s2|) / 2)), a rational fit in g */
    const float a = j2c_abs(s2);
    const int big = a > 0.5f;
    const float g = big ? a * -0.5f + 0.5f : a * a;
    const float r74 = big ? (g >= 0.0f ? j2c_sqrt(g) : -j2c_sqrt(-g)) * -2.0f : a;
    const float P = g * j2c_fb(0xBF012065u) + j2c_fb(0x3F6F163Fu);
    const float Q = (g + j2c_fb(0xC0B18D0Bu)) * g + j2c_fb(0x40B350B7u);
    float as = r74 + (r74 * g * P) / Q;
    if (big) as = as + j2c_fb(0x3FC90FDAu);
    e[0] = j2c_atan2(D2, B);
    e[1] = s2 > 0.0f ? as : -as;
    e[2] = j2c_atan2(C2, A);
}

/* sin and cos by 0x13958's fits: n = round(x * 2/pi), r = x - n pi/2 (two parts), the polynomials, the quadrant */
static inline void j2c_sincos(float x, float* sv, float* cv)
{
    const float k = x * j2c_fb(0x3F22F983u);
    const float h = k + j2c_fb(0x3F000000u | (j2c_bf(k) & 0x80000000u));
    const int n = h >= 2147483520.0f ? 0x7FFFFFFF : h <= -2147483648.0f ? (int)0x80000000 : (int)h;
    const float nf = (float)n;
    float r = x - nf * j2c_fb(0x3FC90FD9u);
    r = r - nf * j2c_fb(0x33A22168u);
    const float r2 = r * r;
    const float sp = ((r2 * j2c_fb(0xB94C8C6Du) + j2c_fb(0x3C088342u)) * r2 + j2c_fb(0xBE2AAAA1u)) * (r2 * r) + r;
    const float cp = ((r2 * j2c_fb(0xBAB24992u) + j2c_fb(0x3D2AA035u)) * r2 + j2c_fb(0xBEFFFFDFu)) * r2 + 1.0f;
    float s = (n & 1) ? cp : sp;
    if (n & 2) s = -s;
    const int n1 = (int)((unsigned)n + 1u);
    float c = (n1 & 1) ? cp : sp;
    if (n1 & 2) c = -c;
    *sv = s; *cv = c;
}

/* 0x13958, order 0 (Rx * Ry * Rz, row vectors) then 0x13640 (matrix -> quaternion) */
static inline j2c_q j2c_e2q(float ax, float ay, float az)
{
    float sx, cx, sy, cy, sz, cz;
    j2c_sincos(ax, &sx, &cx);
    j2c_sincos(ay, &sy, &cy);
    j2c_sincos(az, &sz, &cz);
    float m[3][3];
    const float sxsy = sx * sy, cxsy = cx * sy;
    m[0][0] = cy * cz; m[0][1] = cy * sz; m[0][2] = -sy;
    m[1][0] = sxsy * cz + cx * -sz; m[1][1] = sxsy * sz + cx * cz; m[1][2] = sx * cy;
    m[2][0] = cxsy * cz + -sx * -sz; m[2][1] = cxsy * sz + -sx * cz; m[2][2] = cx * cy;
    j2c_q q;
    const float tr = (m[0][0] + m[1][1]) + m[2][2];
    if (tr > 0.0f) {
        const float s = j2c_sqrt(tr + 1.0f), f = 0.5f / s;
        q.v[3] = s * 0.5f;
        q.v[0] = (m[1][2] - m[2][1]) * f;
        q.v[1] = (m[2][0] - m[0][2]) * f;
        q.v[2] = (m[0][1] - m[1][0]) * f;
    } else {
        static const int nx[3] = { 1, 2, 0 };
        int i = m[1][1] > m[0][0] ? 1 : 0;
        if (m[2][2] > m[i][i]) i = 2;
        const int j = nx[i], k = nx[j];
        const float v = (m[i][i] - (m[j][j] + m[k][k])) + 1.0f;
        const float s = v >= 0.0f ? j2c_sqrt(v) : -j2c_sqrt(-v);
        const float f = s == 0.0f ? s : 0.5f / s;
        q.v[i] = s * 0.5f;
        q.v[3] = (m[j][k] - m[k][j]) * f;
        q.v[j] = (m[i][j] + m[j][i]) * f;
        q.v[k] = (m[i][k] + m[k][i]) * f;
    }
    return q;
}

#define J2C_OP8_MAXJ 56   /* the SPU frame's Euler list: (1008 - 112) / 16 entries */
/* a channel of 0x11190: 1 and *a = its LS address, or 2 and *a = the Euler list's float index */
static inline int j2c_chan(const uint8_t* L, uint32_t S, int type, uint32_t idx, uint32_t* a)
{
    if ((unsigned)(type - 9) <= 3u) { *a = j2c_rw(L, (S + 0x180u) & ~15u) + idx * 4u; return 1; }
    if ((unsigned)type > 8u) { *a = 0; return 1; }
    if (type >= 3 && type <= 5) { *a = idx * 4u + (uint32_t)(type - 3); return 2; }
    static const uint8_t off[9] = { 32, 36, 40, 0, 0, 0, 16, 20, 24 };
    *a = j2c_rw(L, (S + 0x170u) & ~15u) + idx * 48u + off[type];
    return 1;
}

static inline uint32_t j2c_op8(uint8_t* L, uint32_t p, uint32_t S)
{
    const uint32_t n = j2c_rb(L, p + 1), m = j2c_rb(L, p + 2), nc = j2c_rb(L, p + 3), nkt = j2c_rh(L, p + 4);
    const uint32_t curves = p + 8, keys = curves + nc * 8u, jl = keys + nkt * 16u, nj = n + m;
    const uint32_t end = (jl + 2u * nj + 3u) & ~3u;
    if (nj > J2C_OP8_MAXJ) return 0;
    /* an Euler source or destination past the list reads the SPU's stack: decline (in no recording) */
    for (uint32_t c = 0; c < nc; c++) {
        const uint32_t e = curves + 8u * c;
        const int dt = (int8_t)j2c_rb(L, e + 6), st = (int8_t)j2c_rb(L, e + 7);
        if ((dt >= 3 && dt <= 5 && j2c_rh(L, e) >= nj) || (st >= 3 && st <= 5 && j2c_rh(L, e + 2) >= nj)) return 0;
    }
    const uint32_t J = j2c_rw(L, (S + 0x170u) & ~15u);
    float E[J2C_OP8_MAXJ][4];
    /* 1: rotations -> angles */
    for (uint32_t i = 0; i < nj; i++) {
        const uint32_t joint = (uint32_t)(int32_t)(int16_t)j2c_rh(L, jl + 2u * i);
        j2c_q q = j2c_rq(L, J + joint * 48u), ref;
        if (j2c_ref(L, S, joint, &ref)) {
            ref.v[0] = -ref.v[0]; ref.v[1] = -ref.v[1]; ref.v[2] = -ref.v[2];
            q = j2c_qmul(ref, q);
        }
        j2c_q2e(q, E[i]);
        J2C_DBG("in j%u q %g %g %g %g e %g %g %g\n", joint, q.v[0], q.v[1], q.v[2], q.v[3], E[i][0], E[i][1], E[i][2]);
        E[i][3] = E[i][2];
    }
    /* 2: the curves */
    uint32_t ko = keys;
    for (uint32_t c = 0; c < nc; c++) {
        const uint32_t e = curves + 8u * c;
        uint32_t sa, da;
        const int sk = j2c_chan(L, S, (int8_t)j2c_rb(L, e + 7), j2c_rh(L, e + 2), &sa);
        const float x = sk == 2 ? (&E[0][0])[sa] : j2c_rf(L, sa);
        const uint32_t nk = j2c_rh(L, e + 4);
        const int last = (int)nk - 1;
        int seg = -1;
        for (int j = 0; j < last; j++) {
            const float ax = j2c_rf(L, ko + 16u * (uint32_t)j), bx = j2c_rf(L, ko + 16u * (uint32_t)j + 16u);
            if (!(x > bx) && !(ax > x)) { seg = j; break; }
        }
        float v;
        if (seg < 0) {
            v = j2c_rf(L, ko) > x ? j2c_rf(L, ko + 4u) : j2c_rf(L, ko + (uint32_t)last * 16u + 4u);
        } else {
            const uint32_t a = ko + 16u * (uint32_t)seg;
            const float ax = j2c_rf(L, a), av = j2c_rf(L, a + 4), aout = j2c_rf(L, a + 12);
            const float bx = j2c_rf(L, a + 16), bv = j2c_rf(L, a + 20), bin = j2c_rf(L, a + 24);
            const float dx = bx - ax;
            const float t = dx != 0.0f ? (x - ax) / dx : 0.0f, it = 1.0f - t;
            const float t2 = t * t, it2 = it * it, b2 = it * t2, b1 = t * it2;
            const float w3 = t * t2 + b2 * 3.0f, w0 = it * it2 + b1 * 3.0f;
            v = w3 * bv + ((w0 * av + b1 * (dx * aout)) - b2 * (dx * bin));
        }
        J2C_DBG("curve %u src %d:%u x %g seg %d/%d v %g dst %d:%u\n", c, (int8_t)j2c_rb(L, e + 7), j2c_rh(L, e + 2), x, seg, (int)nk,
                v, (int8_t)j2c_rb(L, e + 6), j2c_rh(L, e));
        const int dk = j2c_chan(L, S, (int8_t)j2c_rb(L, e + 6), j2c_rh(L, e), &da);
        if (dk == 2) (&E[0][0])[da] = v;
        else j2c_wf(L, da, v);
        ko += nk * 16u;
    }
    /* 3: angles -> rotations */
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t joint = (uint32_t)(int32_t)(int16_t)j2c_rh(L, jl + 2u * i);
        j2c_q q = j2c_e2q(E[i][0], E[i][1], E[i][2]), ref;
        J2C_DBG("j%u e %g %g %g q %g %g %g %g\n", joint, E[i][0], E[i][1], E[i][2], q.v[0], q.v[1], q.v[2], q.v[3]);
        if (j2c_ref(L, S, joint, &ref)) q = j2c_qmul(ref, q);
        j2c_wq(L, J + joint * 48u, q);
    }
    return end;
}

/* The program's stream reader (the VM's 32-byte state R in its frame, 0x6648 fills it): +4 the step counter, +8 the
 * read pointer into the stream (0 = no stream), +12 / +16 the two data bases (words S+0x15C / S+0x188). */
/* 0x66F8: is this step one the stream names? (counter + 1; the next u16 equal to it is consumed) */
static inline int j2c_sflag(uint8_t* L, uint32_t R)
{
    const uint32_t i = j2c_rw(L, R + 4u) + 1u;
    j2c_ww(L, R + 4u, i);
    const uint32_t q = j2c_rw(L, R + 8u);
    if (!q || j2c_rh(L, q) != i) return 0;
    j2c_ww(L, R + 8u, q + 2u);
    return 1;
}
/* 0x6778 / 0x67C8: the next u16 of the stream + data base 1 / 2 */
static inline uint32_t j2c_sdata(uint8_t* L, uint32_t R, uint32_t base_off)
{
    const uint32_t q = j2c_rw(L, R + 8u);
    j2c_ww(L, R + 8u, q + 2u);
    return j2c_rh(L, q) + j2c_rw(L, R + base_off);
}

/* op 9 0x6CE0 (4-byte step): when the stream names this step, two lists (a u16 count each, then a u16 data offset
 * from base 1) of 16-byte entries {f32 v0, v1, v2, s8 type, -, s16 joint (>= 1000: S+0x134's word + joint - 1000)}
 * set a joint: type 0 scale = (v, 1), 1 rotation = the XYZ Euler angles v (0x13958), 2 translation = (v, v2),
 * 3 scale *= v (w = 1); other types nothing. */
static inline uint32_t j2c_op9(uint8_t* L, uint32_t p, uint32_t S, uint32_t R)
{
    if (!j2c_sflag(L, R)) return p + 4u;
    const uint32_t J = j2c_rw(L, (S + 0x170u) & ~15u), xo = j2c_rw(L, ((S + 0x130u) & ~15u) + 4u);
    for (int k = 0; k < 2; k++) {
        const uint32_t q = j2c_rw(L, R + 8u), n = j2c_rh(L, q);
        j2c_ww(L, R + 8u, q + 2u);
        if (!n) continue;
        uint32_t e = j2c_sdata(L, R, 12u);
        for (uint32_t i = 0; i < n; i++, e += 16u) {
            int32_t joint = (int16_t)j2c_rh(L, e + 14u);
            if (joint - 1000 > -1) joint = joint - 1000 + (int32_t)xo;
            const uint32_t a = J + (uint32_t)joint * 48u;
            const float v0 = j2c_rf(L, e), v1 = j2c_rf(L, e + 4u), v2 = j2c_rf(L, e + 8u);
            switch ((int8_t)j2c_rb(L, e + 12u)) {
            case 0: { const j2c_q s = { { v0, v1, v2, 1.0f } }; j2c_wq(L, a + 32u, s); break; }
            case 1: j2c_wq(L, a, j2c_e2q(v0, v1, v2)); break;
            case 2: { const j2c_q t = { { v0, v1, v2, v2 } }; j2c_wq(L, a + 16u, t); break; }
            case 3: {
                j2c_q s = j2c_rq(L, a + 32u);
                s.v[0] = s.v[0] * v0; s.v[1] = s.v[1] * v1; s.v[2] = s.v[2] * v2; s.v[3] = 1.0f;
                j2c_wq(L, a + 32u, s);
                break;
            }
            default: break;
            }
        }
    }
    return p + 4u;
}

#endif
