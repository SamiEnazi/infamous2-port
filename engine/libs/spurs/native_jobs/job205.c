/* job205.c -- job module 205 (jobmod_46e77f5a9167_e3e00, a particle emitter's step) as one PC function (wws_njob.h):
 * no SPU, no local store, no DMA, no channels.
 *
 * One job: one emitter of an effect (fire, smoke, sparks) for one frame. It makes the emitter's new particles, drops the
 * ones whose time is over, lets them hit the emitter's planes (a hit ends the particle and makes one that bounces off),
 * and builds the sprites of the visible ones: a point each, or a trail of points along the particle's path.
 * Read by: the particles and the state by the same emitter's job next frame (and the game), the sprites by job 203,
 * which puts them in the see-through effects' draw list, and from there by the RSX (here: the draw thread).
 *
 * Parameters: +0 where the state goes (160 bytes, the header's +0x220 .. +0x2BF).
 * Buffer set 1, a list: the header (704 bytes), a 64 x 36 table of light colours when +0x7C is set, with new particles the
 * emission (256 bytes) and the mesh they start on (points, 16 bytes; triangles, 12 bytes), then the particles.
 *   header +0x00 the view's depth axis, +0x10 .. +0x4F its projection, +0x50 .. +0x78 the fade by the light table,
 *     +0x7C, +0x7D which fades, +0x80 .. +0x94 the fade by depth, +0xA0 the 4 side planes of the view, +0x110 the eye,
 *     +0x120 the time, +0x128 .. +0x134 the cursors and ends of the sprites' and the particles' memory,
 *     +0x140 .. +0x1CF how new ones start, +0x17C, +0x180 the fade by distance, +0x1E0 the colours, +0x1F0 the size,
 *     +0x1FC .. +0x20C the bounce, +0x210 the trail's length (s), +0x214 .. +0x216 its points, the colours, a colour each,
 *     +0x220 the box, +0x238 the random seed, +0x240 the emitter's place, +0x270 the planes to hit, +0x290 how many,
 *     +0x294 the sprites, +0x298 how many, +0x29C the particles, +0x2A0 how many, +0x2A4 how many new, +0x2A8 the pull
 *   particle (32 bytes) +0 place, +12 speed, +24 when it began, +28 how long it lasts (a half), +30 its colour
 *   sprite point (28 bytes) +0 place, +12 size, +16 direction (halves), +22 its age 0 .. 1 (a half), +24 colour
 *
 * Differences from the SPU job: plain IEEE floats, true divisions and square roots; a particle's last byte, which nobody
 * sets, is 0 for a new one. PS3_NATIVE_J205=0: off (the SPU job runs).
 * job205_v3.c compiles this file again for AVX2 + FMA3. */
#ifdef J5_V3
#define FX_V3 1
#endif
#include "fx_core.h"

enum { FB_START = 32, FB_MESH = 64, FB_COLOUR = 128 };
static const char* const s_reasons[] = { IO_REASONS, "START_KIND", "MESH", "COLOUR_KEY", NULL };

#define HEAD 704u
#define IN_BYTES 0x40000u              /* the SPU job has 256 KB for everything */
#define OUT_BYTES 0x40000u
#define POINT 28u
#define TRAIL_MAX 256u
#define HIT_MAX 384u                   /* at this many particles a hit makes no new one */

typedef struct {
    uint8_t in[IN_BYTES + 64];
    GUARD(in)
    uint8_t out[OUT_BYTES + 64];
    GUARD(out)
    Rnd r;
} J;

/* sine and cosine of two angles: lanes sin a, sin b, cos a, cos b */
static inline F4 sincos2(float a, float b)
{
    const F4 x = _mm_setr_ps(a, b, 0, 0);
    const F4 q = _mm_mul_ps(_mm_add_ps(x, S(1.57079625f)), S(F32(0x3EA2F983)));
    I4 k = _mm_cvttps_epi32(q);
    k = _mm_add_epi32(k, _mm_castps_si128(_mm_cmplt_ps(q, _mm_setzero_ps())));
    const F4 odd = _mm_castsi128_ps(_mm_slli_epi32(k, 31));
    const F4 r = _mm_xor_ps(MX(_mm_cvtepi32_ps(k), S(F32(0xC0490FDA)), x), odd);
    const F4 r2 = _mm_mul_ps(r, r), r3 = _mm_mul_ps(r, r2), r5 = _mm_mul_ps(r2, r3), r7 = _mm_mul_ps(r2, r5);
    F4 s = MX(r3, S(F32(0xBE2AAAA3)), r);
    s = MX(r5, S(F32(0x3C08873D)), s);
    s = MX(r7, S(F32(0xB94FB21F)), s);
    s = MX(r7, _mm_mul_ps(r2, S(F32(0x362E9C13))), s);
    s = _mm_max_ps(_mm_min_ps(s, S(1.0f)), S(-1.0f));
    const F4 c = _mm_xor_ps(_mm_sqrt_ps(_mm_max_ps(MX(_mm_sub_ps(_mm_setzero_ps(), s), s, S(1.0f)), _mm_setzero_ps())), odd);
    return _mm_movelh_ps(s, c);
}

/* ---- new particles --------------------------------------------------------------------------------- */

static uint32_t begin_new(J* j, const uint8_t* h, const uint8_t* e, const uint8_t* pts, const uint8_t* tris, uint8_t* parts, uint32_t count, uint32_t n)
{
    const uint32_t shape = R32(h + 0x1B4), aim = R32(h + 0x1B8), follow = R32(h + 0x1BC);
    const uint32_t npts = R16(h + 0x1CC), ntris = R16(h + 0x1CE), keys = h[0x215];
    const M4 em = rows(h + 0x240);
    const float up0 = RF(h + 0x194), up1 = RF(h + 0x198), updiff = up1 - up0, upmid = updiff * 0.5f + up0 + 1.57079625f;
    const float v0 = RF(h + 0x184), v1 = RF(h + 0x188), off0 = RF(h + 0x18C), off1 = RF(h + 0x190);
    const int still = fabsf(v0) < 1.0e-4f && fabsf(v1) < 1.0e-4f, at_start = fabsf(off0) < 1.0e-4f && fabsf(off1) < 1.0e-4f;
    const float spread = RF(h + 0x1C0), squash = RF(h + 0x1C4), total = RF(h + 0x1C8);
    const float around_step = RF(e + 0xF4), time0 = RF(e + 0xE0), time_step = RF(e + 0xE4) * TICKS;
    const float life0 = RF(h + 0x19C), life1 = RF(h + 0x1A0);
    const uint32_t now = R32(h + 0x120) + (uint32_t)_mm_cvttss_si32(_mm_set_ss(time0 * TICKS + 0.5f));
    const F4 start = L3(h + 0x140), move0 = LQ(e + 0xC0), move1 = LQ(e + 0xD0), dir0 = L3(h + 0x158);
    const M4 world = columns(e), spin = columns(e + 0x40), moving = columns(e + 0x80);
    const F4 X1 = _mm_setr_ps(1, 0, 0, 0), Y1 = _mm_setr_ps(0, 1, 0, 0);
    float around = RF(e + 0xF0);
    /* a direction comes from +0x158 (aim 0, 1) or from the mesh (aim 2) */
    if (shape > 2 || aim > 2 || (aim == 2 && shape != 2)) return FB_START;
    if (shape == 2 && (!npts || !ntris)) return FB_MESH;

    uint8_t* p = parts + count * 32;
    for (uint32_t i = 0; i < n; i++, p += 32) {
        F4 pos, dir = X1;
        if (shape == 0) pos = start;
        else if (shape == 1) {
            float c[3];
            for (int k = 0; k < 3; k++) c[k] = between(&j->r, RF(h + 0x140 + 4 * k), RF(h + 0x14C + 4 * k));
            pos = _mm_setr_ps(c[0], c[1], c[2], 0);
        } else {                                        /* on the mesh: a triangle by its share, then a place on it */
            float left = total * rnd01(&j->r) - RF(tris);
            const uint8_t* t = tris;
            for (uint32_t k = 1; left > 0.0f && k < ntris; k++) { t += 12; left -= RF(t); }
            const uint32_t i0 = R16(t + 4), i1 = R16(t + 6), i2 = R16(t + 8);
            if (i0 >= npts || i1 >= npts || i2 >= npts) return FB_MESH;
            const F4 a = L3(pts + i0 * 16), b = L3(pts + i1 * 16), c = L3(pts + i2 * 16);
            float u = rnd01(&j->r), v = rnd01(&j->r);
            if (u + v > 1.0f) { u = 1.0f - u; v = 1.0f - v; }
            pos = MA(c, S(1.0f - u - v), MA(a, S(u), _mm_mul_ps(b, S(v))));
            if (aim == 2) dir = unit(cross(_mm_sub_ps(b, a), _mm_sub_ps(c, a)), X1);
        }
        pos = xyz0(MA(S((float)i), move1, _mm_add_ps(pos, move0)));
        F4 vel = _mm_setzero_ps();
        if (!still) {
            if (aim == 0) dir = dir0;
            else if (aim == 1) dir = unit(_mm_sub_ps(pos, dir0), X1);
            if (!at_start) pos = MA(dir, S(between(&j->r, off0, off1)), pos);
            float az = around, el = upmid;
            if (spread != 0.0f) {
                az = spread * (rnd01(&j->r) - 0.5f) * around_step + around;
                el = spread * (rnd01(&j->r) - 0.5f) * updiff + upmid;
            }
            const float speed = between(&j->r, v0, v1);
            float sc[4]; _mm_storeu_ps(sc, sincos2(az, el));
            const float lx = sc[3] * sc[2] * speed, ly = sc[3] * sc[0] * speed, lz = speed * sc[1] * squash;
            F4 side = cross(X1, dir);
            if (dot3(side, side) < 1.0e-4f) side = cross(Y1, dir);
            F4 top = cross(dir, side);
            side = unit(side, X1);                       /* a zero aim: 1/0 would make every particle NaN (finite on the SPU) */
            top = unit(top, Y1);
            vel = MA(S(lz), dir, MA(S(ly), top, _mm_mul_ps(S(lx), side)));
            around += around_step;
        }
        W32(p + 24, now + (uint32_t)_mm_cvttss_si32(_mm_set_ss((float)i * time_step + 0.5f)));
        W16(p + 28, to_half(between(&j->r, life0, life1)));
        const uint32_t pick = rnd30(&j->r) % 255 + 1;
        uint32_t key = 0;
        if (keys > 1 && pick > e[0xF9]) for (key = 1; key < keys - 1 && pick > e[0xF9 + key]; key++) { }
        p[30] = (uint8_t)key; p[31] = 0;
        if (e[0xF8]) {                                  /* it stays where it began while the emitter moves on */
            const F4 w = place(&world, pos);
            F4 v = vel;
            if (follow == 0) v = _mm_add_ps(turn(&world, vel), place(&spin, w));
            else if (follow == 1) v = turn(&world, vel);
            else if (follow > 3) v = _mm_setzero_ps();
            pos = place(&em, w);
            vel = follow == 3 ? v : turn(&em, _mm_sub_ps(v, place(&moving, w)));
        }
        float f[4];
        _mm_storeu_ps(f, pos); WF(p + 0, f[0]); WF(p + 4, f[1]); WF(p + 8, f[2]);
        _mm_storeu_ps(f, vel); WF(p + 12, f[0]); WF(p + 16, f[1]); WF(p + 20, f[2]);
    }
    return 0;
}

/* ---- a particle and the planes ----------------------------------------------------------------------- */

/* p is `age` s old: when it is behind a plane and going on, its life ends where it met the plane, and one that bounces
 * off begins there. Returns the age its path ends at. */
static float hit_planes(J* j, const uint8_t* h, uint8_t* parts, uint8_t* p, float age, uint32_t* count, uint32_t room, F4 pull)
{
    const F4 pos0 = L3(p), vel0 = _mm_setr_ps(RF(p + 12), RF(p + 16), RF(p + 20), 0);
    F4 dv = _mm_mul_ps(pull, S(age));
    const F4 vel = _mm_add_ps(vel0, dv), pos = MA(MA(dv, S(0.5f), vel0), S(age), pos0);
    const uint32_t n = h[0x290];
    for (uint32_t k = 0; k < n; k++) {
        const F4 pl = LQ(h + 0x270 + k * 16);
        const float d = lane(pl, 3);
        if (!(dot3(pl, pos) - d < 0.0f) || dot3(vel, pl) > 0.0f) continue;
        const float a = dot3(pull, pl) * 0.5f, b = dot3(vel0, pl), c = dot3(pos0, pl) - d;
        float t;                                        /* 0 of a t^2 + b t + c */
        if (fabsf(a) < 1.0e-4f) t = fabsf(b) < 1.0e-4f ? age : -c / b;
        else {
            const float disc = b * b - a * 4.0f * c;
            if (disc < 0.0f) t = 0.0f;
            else {
                const float r = disc > 1.17549435e-38f ? root(disc) : 0.0f;
                if (r < 1.0e-4f) t = b * -0.5f / a;
                else {
                    const float q = ((b < 0.0f ? -r : r) + b) * -0.5f, t0 = q / a, t1 = c / q;
                    const float lo = t0 > t1 ? t1 : t0, hi = t0 > t1 ? t0 : t1;
                    t = lo < 1.0e-4f ? hi : lo;
                }
            }
        }
        if (!(t > 0.0f) || *count == HIT_MAX || *count >= room) { W16(p + 28, to_half(age)); return age; }
        const float life = from_half(R16(p + 28));
        if (t > life) continue;
        W16(p + 28, to_half(t));
        dv = _mm_mul_ps(pull, S(t));
        F4 v = _mm_add_ps(vel0, dv);
        const F4 at = MA(MA(dv, S(0.5f), vel0), S(t), pos0);
        const float into = dot3(pl, v);
        if (into > -1.0e-4f) return t;
        const F4 in = _mm_mul_ps(S(into), xyz0(pl)), along = _mm_sub_ps(v, in);
        const float keep = 1.0f - between(&j->r, RF(h + 0x204), RF(h + 0x208));
        const float back = between(&j->r, RF(h + 0x1FC), RF(h + 0x200));
        v = _mm_sub_ps(_mm_mul_ps(along, S(keep)), _mm_mul_ps(in, S(back)));
        const float l = dot3(v, v);
        if (l > 1.0e-4f) {                              /* turned some way to a random direction away from the plane */
            float r[3];
            for (int q = 0; q < 3; q++) r[q] = rnd01(&j->r) * 200.0f - 100.0f;
            F4 way = unit(_mm_setr_ps(r[0], r[1], r[2], 0), _mm_setr_ps(0, 0, 1, 0));
            if (dot3(way, pl) < 0.0f) way = _mm_sub_ps(_mm_setzero_ps(), way);
            v = MA(_mm_sub_ps(_mm_mul_ps(way, S(root(l))), v), S(RF(h + 0x20C)), v);
        }
        uint8_t* c2 = parts + (*count)++ * 32;
        float f[4];
        _mm_storeu_ps(f, at); WF(c2 + 0, f[0]); WF(c2 + 4, f[1]); WF(c2 + 8, f[2]);
        _mm_storeu_ps(f, v); WF(c2 + 12, f[0]); WF(c2 + 16, f[1]); WF(c2 + 20, f[2]);
        W32(c2 + 24, R32(p + 24) + (uint32_t)_mm_cvttss_si32(_mm_set_ss(t * TICKS + 0.5f)));
        W16(c2 + 28, to_half(life - t));
        c2[30] = p[30]; c2[31] = 0;
        return t;
    }
    return age;
}

/* ---- the job --------------------------------------------------------------------------------------- */

/* a plane in the emitter's own space, its normal 1 long */
static void plane_in(uint8_t* p, F4 r0, F4 r1, F4 r2, F4 t)
{
    const F4 a = LQ(p);
    F4 n = MA(r2, Z(a), MA(r1, Y(a), _mm_mul_ps(r0, X(a))));
    n = with_w(n, lane(a, 3) + dot3(t, n));
    SQ(p, unit(n, n));
}

/* the emitter's step on h: the particles in place, the sprites into j->out (*points of them). Returns the reason bits. */
static uint32_t step(J* j, uint8_t* h, const uint8_t* table, const uint8_t* e, const uint8_t* pts, const uint8_t* tris, uint8_t* parts, uint32_t room, uint32_t* points)
{
    const M4 m = rows(h + 0x240);
    {
        F4 a = cross(m.y, m.z), b = cross(m.z, m.x), c = cross(m.x, m.y), d = _mm_setzero_ps();
        const F4 k = S(inv(dot3(c, m.z)));
        a = _mm_mul_ps(a, k); b = _mm_mul_ps(b, k); c = _mm_mul_ps(c, k);
        _MM_TRANSPOSE4_PS(a, b, c, d);                  /* the inverse's columns; its rows with the offset: */
        const F4 nt = _mm_sub_ps(_mm_setzero_ps(), m.t), t = MA(c, Z(nt), MA(b, Y(nt), _mm_mul_ps(a, X(nt))));
        F4 r0 = a, r1 = b, r2 = c, r3 = with_w(t, 1.0f);
        _MM_TRANSPOSE4_PS(r0, r1, r2, r3);
        for (uint32_t i = 0; i < 4; i++) plane_in(h + 0xA0 + i * 16, r0, r1, r2, m.t);
        for (uint32_t i = 0; i < h[0x290]; i++) plane_in(h + 0x270 + i * 16, r0, r1, r2, m.t);
    }
    const F4 eye = place(&m, LQ(h + 0x110));
    rnd_seed(&j->r, R32(h + 0x238));
    uint32_t count = R32(h + 0x2A0);
    const uint32_t n_new = R32(h + 0x2A4);
    if (n_new) {
        const uint32_t why = begin_new(j, h, e, pts, tris, parts, count, n_new);
        if (why) return why;
        count += n_new;
    }

    const F4 one = S(1.0f), zero = _mm_setzero_ps(), half = S(0.5f);
    const uint32_t steps = h[0x214], np = steps + 1, keys = h[0x215], own_colour = h[0x216];
    const float trail = RF(h + 0x210), inv_trail = inv(trail), inv_steps = 0x1.fffffep-1f * inv((float)steps);   /* a hair short of the end, as the PS3 */
    const float far1 = RF(h + 0x180), far_span = far1 - RF(h + 0x17C), inv_span = 1.0f / (far_span > 1.0f ? far_span : 1.0f);
    const uint32_t now = R32(h + 0x120);
    const F4 pull = L3(h + 0x2A8), size_k = L3(h + 0x1F0);
    const int planes = h[0x290] != 0, table_on = h[0x7C] != 0, depth_on = h[0x7D] != 0;
    F4 px = LQ(h + 0xA0), py = LQ(h + 0xB0), pz = LQ(h + 0xC0), pw = LQ(h + 0xD0);
    _MM_TRANSPOSE4_PS(px, py, pz, pw);
    I4 col[57];                                         /* the colours, byte by byte; [0] is the word before them */
    if (!own_colour) for (uint32_t i = 0; i <= keys; i++) { int32_t w; memcpy(&w, h + 0x1DC + i * 4, 4); col[i] = _mm_cvtepu8_epi32(_mm_cvtsi32_si128(w)); }

    const F4 none_lo = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF)), none_hi = _mm_castsi128_ps(_mm_set1_epi32(-1));
    F4 box_lo = none_lo, box_hi = none_hi;
    uint32_t kept = 0, made = 0;
    uint8_t* v = j->out;
    F4 pos[TRAIL_MAX], vel[TRAIL_MAX];                  /* pos: the size in w */
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t* q = parts + i * 32;
        const float age = (float)(int32_t)(now - R32(q + 24)) * F32(0x3A360B60);
        const float life = from_half(R16(q + 28));
        const int alive = life > age;
        if (!alive && !(life + trail - age > 0.0f)) continue;
        uint8_t* p = parts + kept++ * 32;
        if (p != q) memcpy(p, q, 32);
        if (age < 0.0f) continue;
        float end = alive ? age : life;
        if (alive && planes) end = hit_planes(j, h, parts, p, age, &count, room, pull);
        const float from = age - trail > 0.0f ? age - trail : 0.0f;
        const float dt = inv_steps * (end - from), df = inv_trail * dt, old = inv_trail * (age - from);

        /* the points of its path, the oldest first, and the box around them */
        const F4 p0 = LQ(p), v0 = _mm_setr_ps(RF(p + 12), RF(p + 16), RF(p + 20), 0);
        F4 lo = none_lo, hi = none_hi;
        {
            float t = from, f = old;
            for (uint32_t k = 0; k < np; k++) {
                const F4 tt = S(t), dv = _mm_mul_ps(pull, tt), at = MX(MA(dv, half, v0), tt, p0), size = S(curve(f, size_k));
                vel[k] = _mm_add_ps(v0, dv);
                pos[k] = _mm_blend_ps(at, size, 8);
                lo = _mm_min_ps(lo, _mm_sub_ps(at, size));       /* the first one replaces the marker (no number) */
                hi = _mm_max_ps(hi, _mm_add_ps(at, size));
                f -= df; t += dt;
            }
        }
        F4 s = _mm_max_ps(_mm_mul_ps(px, X(lo)), _mm_mul_ps(px, X(hi)));
        s = _mm_add_ps(s, _mm_max_ps(_mm_mul_ps(py, Y(lo)), _mm_mul_ps(py, Y(hi))));
        s = _mm_add_ps(s, _mm_max_ps(_mm_mul_ps(pz, Z(lo)), _mm_mul_ps(pz, Z(hi))));
        if (_mm_movemask_ps(_mm_cmplt_ps(_mm_sub_ps(s, pw), zero))) continue;

        const F4 from_eye = xyz0(_mm_sub_ps(_mm_mul_ps(_mm_add_ps(lo, hi), half), eye));
        float alpha = clamp01((far1 - root(dot3(from_eye, from_eye))) * inv_span);
        if (table_on) alpha *= 1.0f - by_table(h, table, from_eye);
        if (depth_on) alpha *= 1.0f - by_depth(h, from_eye);
        if (alpha < F32(0x3B808080)) continue;

        box_lo = _mm_min_ps(box_lo, lo); box_hi = _mm_max_ps(box_hi, hi);
        if ((made + np) * POINT > OUT_BYTES) return IO_SIZE;
        const float alpha1 = alpha * F32(0x3F7FFFFF);
        I4 rgba = _mm_setzero_si128();
        if (own_colour) {
            if (p[30] > 55) return FB_COLOUR;
            int32_t w; memcpy(&w, h + 0x1E0 + p[30] * 4u, 4);
            rgba = _mm_cvtepu8_epi32(_mm_cvtsi32_si128(w));
        }
        float f = old, young = 1.0f - old;
        for (uint32_t k = 0; k < np; k++, v += POINT) {
            if (!own_colour) {                          /* between the two colours around its age */
                const float at = f * (float)keys;
                const int32_t last = (int32_t)keys - 1;
                int32_t k0 = _mm_cvttss_si32(_mm_set_ss(at)); const float fl = (float)k0;
                int32_t k1 = at > fl ? k0 + 1 : k0; k0 = fl > at ? k0 - 1 : k0;
                k0 = k0 > last ? last : k0; k1 = k1 > last ? last : k1;
                const float u = at - (float)k0;
                k0 = k0 < -1 ? -1 : k0; k1 = k1 < -1 ? -1 : k1;
                const I4 c0 = col[k0 + 1], c1 = col[k1 + 1];
                const F4 a = _mm_cvtepi32_ps(c0), b = _mm_cvtepi32_ps(c1), r = S(F32(0x3F7FBE76));
                const I4 rise = _mm_add_epi32(c0, _mm_cvttps_epi32(_mm_mul_ps(S(u), _mm_sub_ps(_mm_add_ps(b, r), a))));
                const I4 fall = _mm_add_epi32(c1, _mm_cvttps_epi32(_mm_mul_ps(_mm_sub_ps(one, S(u)), _mm_sub_ps(_mm_add_ps(a, r), b))));
                rgba = _mm_blendv_epi8(fall, rise, _mm_cmpgt_epi32(c1, c0));
                rgba = _mm_and_si128(_mm_blendv_epi8(rgba, c0, _mm_cmpeq_epi32(c0, c1)), _mm_set1_epi32(255));
            }
            const F4 way = unit(vel[k], _mm_setr_ps(1, 0, 0, 0));
            const int32_t al = _mm_cvttss_si32(_mm_set_ss((float)_mm_extract_epi32(rgba, 3) * alpha1 + 0.5f));
            const I4 c = _mm_shuffle_epi8(_mm_insert_epi32(rgba, al, 3), _mm_setr_epi8(0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1));
            SQ(v, pos[k]);
            _mm_storeu_si128((I4*)(v + 16), _mm_unpacklo_epi64(to_half4(with_w(way, young)), c));
            f -= df; young += df;
        }
        made += np;
    }

    float b[4];
    _mm_storeu_ps(b, box_lo); for (int i = 0; i < 3; i++) WF(h + 0x220 + i * 4, b[i]);
    _mm_storeu_ps(b, box_hi); for (int i = 0; i < 3; i++) WF(h + 0x22C + i * 4, b[i]);
    W32(h + 0x298, made); W32(h + 0x2A0, kept); W32(h + 0x2A4, 0);
    *points = made;
    return 0;
}

static int run_job(wws_njob* nj)
{
    static FX_TLS J* s_j;
    J* j = s_j;
    if (!j) { j = s_j = (J*)malloc(sizeof *j); if (!j) return io_decline(nj, IO_MEM, 0, sizeof *j); }
    GUARD_ON(j, in); GUARD_ON(j, out);
    if (!nj->params || nj->params_len < 4) return io_decline(nj, IO_PARAM, 0, nj->params_len);
    const uint32_t state = R32(nj->params);
    uint8_t* h = (uint8_t*)(((uintptr_t)j->in + 15) & ~(uintptr_t)15);
    const uint32_t have = io_gather(nj, 1, h, IN_BYTES);
    if (!have) return 0;
    if (have < HEAD || h[0x290] > 2 || (state & 15)) return io_decline(nj, IO_SIZE, state, have);

    uint32_t at = HEAD;
    const uint8_t *table = NULL, *e = NULL, *pts = NULL, *tris = NULL;
    if (h[0x7C]) { table = h + at; at += LIGHT_TABLE; }
    const uint32_t count = R32(h + 0x2A0), n_new = R32(h + 0x2A4);
    if (n_new) {
        e = h + at; at += 256;
        pts = h + at; at += R16(h + 0x1CC) * 16u;
        tris = h + at; at += R16(h + 0x1CE) * 12u;
        at = (at + 15) & ~15u;
    }
    const uint32_t room = at < IN_BYTES ? (IN_BYTES - at) / 32 : 0;
    if (count > room || n_new > room - count || at + count * 32 > have) return io_decline(nj, IO_SIZE, count, n_new);
    if (h[0x215] > 56) return io_decline(nj, FB_COLOUR, 0, h[0x215]);
    if (!io_cursor(nj, R32(h + 0x128)) || !io_cursor(nj, R32(h + 0x130))) return io_decline(nj, IO_EA, R32(h + 0x128), R32(h + 0x130));
    uint32_t points = 0;
    const uint32_t why = step(j, h, table, e, pts, tris, h + at, room, &points);
    if (why) return io_decline(nj, why, R32(h + 0x1B4) << 8 | R32(h + 0x1B8), h[0x215]);

    const uint32_t size = points * POINT, kept = R32(h + 0x2A0) * 32;
    const uint32_t vea = take(nj, R32(h + 0x128), R32(h + 0x12C), (size + 15) & ~15u);
    const uint32_t pea = take(nj, R32(h + 0x130), R32(h + 0x134), kept);
    W32(h + 0x294, vea); W32(h + 0x29C, pea);
    nj->put(nj, state, h + 0x220, 160, NULL);
    if (pea) io_put(nj, pea, h + at, kept);
    if (vea) put_open(nj, vea, j->out, size);
    return 1;
}
static int run205(wws_njob* nj) { return run_spu_floats(nj, run_job); }

#ifdef J5_V3
const wws_nmod wws_nmod_205_v3 = { 205, "particles", run205, NULL, s_reasons, 0x2u, 0 };
#else
const wws_nmod wws_nmod_205 = { 205, "particles", run205, NULL, s_reasons, 0x2u, 0 };
#endif

#pragma clang attribute pop
