/* job206.c -- job 206 as a whole PC function: the small solid pieces an effect throws about (chips, stones, shells), each
 * with a place, a turn and a spin of its own.
 *
 * One effect a job. New pieces are thrown from the emitter, old ones are dropped, every piece moves and turns on, may be
 * pushed up by a whirl the player makes, fades by its age and its distance, and those in view come out as instances of
 * 24 bytes: two packed axes of the turn, the place, half size, half strength. All places are in the effect's own space.
 *
 * A piece may touch up to two planes, as a ball or with the corners of its shape: every touching point pushes back, rubs
 * and turns the piece, all points solved together.
 *
 * Not here, and declined by name (no recording has them): a list of pieces thrown by the main thread (LIST_IN), an emitter
 * with a kind of place or direction not seen (EMITTER). Nothing is written before the job is sure of itself. */
#ifdef J6_V3
#define FX_V3 1
#endif
#include "fx_core.h"

enum { FB_LIST_IN = 32, FB_EMITTER = 64 };
static const char* const s_reasons[] = { IO_REASONS, "LIST_IN", "EMITTER", NULL };

#define HEAD    0x390u      /* the effect */
#define OUT_AT  0x260u      /* the part of it that goes back: 0x130 bytes */
#define EMITTER 256u
#define PIECE   80u         /* turn 4 floats | place, size | speed 3, spin 3, ticks of birth and death | flags | word */
#define INST    24u
#define IN_BYTES 0x10000u   /* what the job can be given and make (the SPU had 0x6C00) */
#define PIECES  (IN_BYTES / PIECE)
#define TOUCHES 32u         /* points of one piece that touch or rub; more are left out, as in the original */
#define NO_END  3.0e38f

/* a touching point: how much of the step was free, its speed into the plane, the most it may push; from the piece's middle,
 * the way it pushes, and what one unit of push does to the piece's speed and spin */
typedef struct { float weight, speed, most, pad; F4 arm, way, line, spin; } Touch;

typedef struct {
    uint8_t in[IN_BYTES + 64]; GUARD(in)
    uint8_t out[PIECES * INST + 64]; GUARD(out)
    uint8_t loose[IN_BYTES];    /* which bytes of the pieces mean nothing: zeros outside a job */
    Rnd r;
    Touch touch[TOUCHES]; GUARD(touch)
    float pull[TOUCHES * TOUCHES], lu[TOUCHES * TOUCHES], push[TOUCHES]; GUARD(push)   /* point on point; scratch; the answer */
    uint32_t touches;
} J;

/* the bytes of a new piece nothing is ever put in (66, 67, 72..79): told to the checks, zero for the game */
static void nobodys(uint8_t* p, uint32_t n, int v) { for (uint32_t i = 0; i < n; i++, p += PIECE) { memset(p + 66, v, 2); memset(p + 72, v, 8); } }

#define NEG(v) _mm_xor_ps(v, _mm_set1_ps(-0.0f))
static inline F4 V3F(const uint8_t* p) { return _mm_setr_ps(RF(p), RF(p + 4), RF(p + 8), 0.0f); }
static inline void put3(uint8_t* p, F4 v) { float f[4]; _mm_storeu_ps(f, v); WF(p, f[0]); WF(p + 4, f[1]); WF(p + 8, f[2]); }
/* the products whole into the sums: places far from the world's middle */
static inline F4 turn_x(const M4* m, F4 v) { return MX(m->z, Z(v), MX(m->y, Y(v), _mm_mul_ps(m->x, X(v)))); }
static inline F4 place_x(const M4* m, F4 v) { return _mm_add_ps(turn_x(m, v), m->t); }
static inline F4 cross_x(F4 a, F4 b) { const F4 t = MX(NEG(b), YZX(a), _mm_mul_ps(a, YZX(b))); return YZX(t); }
/* seconds to the effects' ticks; what does not fit stays at the end of the range */
static inline uint32_t ticks(float s)
{
    const float f = s * TICKS + 0.5f;
    return f >= 2147483648.0f ? 0x7FFFFFFFu : (uint32_t)_mm_cvttss_si32(_mm_set_ss(f));
}
static inline float at2(const M4* m, int row, int col) { const F4 v = row == 0 ? m->x : row == 1 ? m->y : m->z; return lane(v, col); }

/* out of the world: the effect's place at p (three rows and an offset) the other way round */
static M4 inverse(const uint8_t* p)
{
    const F4 a = L3(p), b = L3(p + 16), c = L3(p + 32), d = L3(p + 48);
    const F4 bc = cross_x(b, c), ca = cross_x(c, a), ab = cross_x(a, b);
    const F4 k = S(inv(dot3(ab, c)));
    F4 x = bc, y = ca, z = ab, w = _mm_setzero_ps();
    _MM_TRANSPOSE4_PS(x, y, z, w);
    M4 m = { _mm_mul_ps(xyz0(x), k), _mm_mul_ps(xyz0(y), k), _mm_mul_ps(xyz0(z), k), w };
    const M4 whole = { xyz0(x), xyz0(y), xyz0(z), w };
    m.t = _mm_mul_ps(turn_x(&whole, NEG(d)), k);
    return m;
}
/* a plane of the world (normal, distance) in the effect's space, of length one */
static void plane_in(uint8_t* p, const uint8_t* own, const M4* back)
{
    const F4 n = L3(p);
    const F4 q = _mm_setr_ps(dot3(n, L3(own)), dot3(n, L3(own + 16)), dot3(n, L3(own + 32)), 0);
    const F4 r = with_w(q, RF(p + 12) + dot3(back->t, q));
    const float l = dot3(r, r);
    SQ(p, l > F32(0x0DA2425F) ? _mm_mul_ps(r, S(1.0f / root(l))) : r);
}

/* a * b + c, rounded once */
static inline float ma1(float a, float b, float c) { return (float)((double)a * b + c); }
/* 1 / root(l), rounded once: a turn made unit length again every step must not grow */
static inline float unit_by(float l) { return l > 0.0f ? (float)(1.0 / _mm_cvtsd_f64(_mm_sqrt_sd(_mm_setzero_pd(), _mm_set_sd(l)))) : 3.0e38f; }

/* ---- turns ------------------------------------------------------------------------------------------------------ */
static void sin_cos(float x, float* s, float* c)
{
    const float h = (x + F32(0x3FC90FDA)) * F32(0x3EA2F983);
    if (!(fabsf(h) < 8388608.0f)) { *s = 0; *c = 1; return; }
    const int32_t k = _mm_cvttss_si32(_mm_set_ss(h)) - (h < 0.0f);
    float v = ma1((float)k, F32(0xC0490FDA), x);
    if (k & 1) v = -v;
    const float q = v * v, a = v * q, b = q * a, d = q * b;
    float t = ma1(d, q * F32(0x362E9C13), ma1(d, F32(0xB94FB21F), ma1(b, F32(0x3C08873D), ma1(a, F32(0xBE2AAAA3), v))));
    t = t > 1.0f ? 1.0f : t; t = -1.0f > t ? -1.0f : t;
    const float o = root(fabsf(ma1(-t, t, 1.0f)));
    *s = t; *c = k & 1 ? -o : o;
}
static F4 on_ball(float a, float b, float size)
{
    float sa, ca, sb, cb;
    sin_cos(a, &sa, &ca); sin_cos(b, &sb, &cb);
    return _mm_setr_ps(size * (cb * ca), size * (cb * sa), size * sb, 0);
}
static F4 from_axes(const M4* m)
{
    const float xx = at2(m, 0, 0), yy = at2(m, 1, 1), zz = at2(m, 2, 2);
    float q[4];
    if (xx + yy + zz > 0.0f) {
        const float s = root(xx + yy + zz + 1.0f), k = 0.5f / s;
        q[0] = (at2(m, 1, 2) - at2(m, 2, 1)) * k; q[1] = (at2(m, 2, 0) - at2(m, 0, 2)) * k;
        q[2] = (at2(m, 0, 1) - at2(m, 1, 0)) * k; q[3] = s * 0.5f;
    } else {
        int i = yy > xx;
        if (zz > (i ? yy : xx)) i = 2;
        const int j = (i + 1) % 3, l = (i + 2) % 3;
        const float s = root(fabsf(at2(m, i, i) - (at2(m, j, j) + at2(m, l, l)) + 1.0f)), k = s == 0.0f ? 0.0f : 0.5f / s;
        q[i] = s * 0.5f;
        q[3] = (at2(m, j, l) - at2(m, l, j)) * k;
        q[j] = (at2(m, i, j) + at2(m, j, i)) * k;
        q[l] = (at2(m, i, l) + at2(m, l, i)) * k;
    }
    return _mm_loadu_ps(q);
}
/* q after turning by the half angles h */
static F4 turned(F4 q, F4 h)
{
    const F4 m = _mm_sub_ps(_mm_setzero_ps(), h);
    const F4 hwz = _mm_shuffle_ps(h, h, _MM_SHUFFLE(0, 1, 2, 3)), mwz = _mm_shuffle_ps(m, m, _MM_SHUFFLE(0, 1, 2, 3));  /* w z y x */
    const F4 a = _mm_blend_ps(hwz, mwz, 12);                                                                         /* w z -y -x */
    const F4 b = _mm_blend_ps(_mm_shuffle_ps(h, h, _MM_SHUFFLE(1, 0, 3, 2)), _mm_shuffle_ps(m, m, _MM_SHUFFLE(1, 0, 3, 2)), 9);   /* -z w x -y */
    const F4 c = _mm_blend_ps(_mm_shuffle_ps(h, h, _MM_SHUFFLE(2, 3, 0, 1)), _mm_shuffle_ps(m, m, _MM_SHUFFLE(2, 3, 0, 1)), 10);  /* y -x w -z */
    const F4 r = _mm_add_ps(q, MX(Z(q), c, MX(Y(q), b, MX(X(q), a, _mm_mul_ps(h, _mm_shuffle_ps(q, q, 0xFF))))));
    const float l = sum3(_mm_mul_ps(r, r)) + lane(r, 3) * lane(r, 3);
    return _mm_mul_ps(r, S(unit_by(l)));
}
/* the nine numbers of a turn; its axes are (y0 x1 z2), (z0 y1 x2), (x0 z1 y2) */
typedef struct { F4 x, y, z; } Nine;
static inline Nine nine(F4 q)
{
    const F4 two = _mm_add_ps(q, q), a = _mm_shuffle_ps(q, q, _MM_SHUFFLE(0, 1, 0, 2)), b = YZX(q), w2 = _mm_shuffle_ps(two, two, 0xFF);
    const Nine n = { MX(a, two, _mm_mul_ps(b, w2)), MX(NEG(a), _mm_add_ps(a, a), MX(NEG(b), _mm_add_ps(b, b), S(1.0f))),
                     MX(NEG(a), w2, _mm_mul_ps(b, two)) };
    return n;
}
static M4 axes_of(F4 q)
{
    const Nine n = nine(q);
    const M4 m = { xyz0(_mm_blend_ps(_mm_blend_ps(n.x, n.y, 1), n.z, 4)), xyz0(_mm_blend_ps(_mm_blend_ps(n.y, n.z, 1), n.x, 4)),
                   xyz0(_mm_blend_ps(_mm_blend_ps(n.z, n.x, 1), n.y, 4)), _mm_setzero_ps() };
    return m;
}
/* three parts of an axis in 11, 11 and 10 bits */
static inline uint32_t part(float v, float most, float half)
{
    const float f = (v * most - 1.0f) * 0.5f;
    return !(half > f) ? (uint32_t)(int32_t)half : f > -half - 1.0f ? (uint32_t)_mm_cvttss_si32(_mm_set_ss(f)) : (uint32_t)(-(int32_t)half - 1);
}
static inline uint32_t axis(float x, float y, float z)
{
    return (part(x, 2047.0f, 1023.0f) & 2047) | (part(y, 2047.0f, 1023.0f) & 2047) << 11 | part(z, 1023.0f, 511.0f) << 22;
}

/* ---- new pieces ------------------------------------------------------------------------------------------------- */
static inline int tiny(const uint8_t* p) { return 1.0e-4f > fabsf(RF(p)) && 1.0e-4f > fabsf(RF(p + 4)); }
static inline float ranged(J* j, const uint8_t* p) { return between(&j->r, RF(p), RF(p + 4)); }

/* a place on the emitter's mesh: a triangle by its part of the whole area, then anywhere in it. 0 = not a mesh */
static int on_mesh(J* j, const uint8_t* s, const uint8_t* e, F4* at)
{
    const uint32_t points = R16(s + 460), faces = R16(s + 462);
    const uint8_t* f = e + EMITTER + 16 * points;
    if (!faces) return 0;
    float left = between(&j->r, 0.0f, RF(s + 456)) - RF(f);
    for (uint32_t k = 1; left > 0.0f && k < faces; k++) { f += 12; left -= RF(f); }
    const uint32_t a = R16(f + 4), b = R16(f + 6), c = R16(f + 8);
    if (a >= points || b >= points || c >= points) return 0;
    float u = between(&j->r, 0.0f, 1.0f), v = between(&j->r, 0.0f, 1.0f);
    if (u + v > 1.0f) { u = 1.0f - u; v = 1.0f - v; }
    e += EMITTER;
    *at = xyz0(MX(L3(e + 16 * c), S(1.0f - u - v), MX(L3(e + 16 * a), S(u), _mm_mul_ps(L3(e + 16 * b), S(v)))));
    return 1;
}

static int throw_new(J* j, const uint8_t* s, const uint8_t* e, const M4* back, uint8_t* p, uint32_t n)
{
    const uint32_t from = R32(s + 436), how = R32(s + 440), space = R32(s + 444);
    if (from > 2 || (how && (from == 2 || !tiny(s + 388)))) return 0;
    const int still = tiny(s + 388), no_lead = tiny(s + 396);
    const float lo = RF(s + 404), wide = RF(s + 408) - lo, mid = lo + wide * 0.5f + F32(0x3FC90FDA);
    const float shake = RF(s + 448), round = RF(e + 244);
    float angle = RF(e + 240);
    const M4 own = columns(e);
    const uint32_t now = R32(s + 288);
    for (uint32_t k = 0; k < n; k++, p += PIECE) {
        F4 at = V3F(s + 320), v = _mm_setzero_ps();
        if (from == 1) {
            const float x = between(&j->r, RF(s + 320), RF(s + 332)), y = between(&j->r, RF(s + 324), RF(s + 336));
            at = _mm_setr_ps(x, y, between(&j->r, RF(s + 328), RF(s + 340)), 0);
        } else if (from == 2 && !on_mesh(j, s, e, &at)) return 0;
        at = MX(S((float)k), L3(e + 208), _mm_add_ps(at, L3(e + 192)));
        if (!still) {
            const F4 d = V3F(s + 344);
            if (!no_lead) at = MX(d, S(ranged(j, s + 396)), at);
            float a = angle, b = mid;
            if (shake != 0.0f) {
                const float da = shake * between(&j->r, -0.5f, 0.5f) * round, db = shake * between(&j->r, -0.5f, 0.5f) * wide;
                a = angle + da; b = mid + db;                /* (the sums rounded apart: the angle may be near a quarter turn) */
            }
            const float speed = ranged(j, s + 388), along = RF(s + 452);
            const F4 w = _mm_mul_ps(on_ball(a, b, speed), _mm_setr_ps(1.0f, 1.0f, along, 0));
            F4 u = cross_x(_mm_setr_ps(1, 0, 0, 0), d);
            if (1.0e-4f > dot3(u, u)) u = cross_x(_mm_setr_ps(0, 1, 0, 0), d);
            F4 t = cross_x(d, u);
            u = _mm_mul_ps(u, S(unit_by(dot3(u, u)))); t = _mm_mul_ps(t, S(unit_by(dot3(t, t))));
            v = MX(Z(w), d, MX(Y(w), t, _mm_mul_ps(X(w), u)));
            angle += round;
        }
        const float f = (float)k * (RF(e + 228) * TICKS) + 0.5f;
        const uint32_t birth = now + ticks(RF(e + 224)) + (f >= 2147483648.0f ? 0x7FFFFFFFu : (uint32_t)_mm_cvttss_si32(_mm_set_ss(f)));
        W32(p + 56, birth);
        W32(p + 60, birth + ticks(ranged(j, s + 412)));
        if (e[248]) {                                        /* thrown in the emitter's space */
            const F4 q = place_x(&own, at);
            F4 u = _mm_setzero_ps();
            if (space == 0) { const M4 was = columns(e + 64); u = _mm_add_ps(turn_x(&own, v), xyz0(place_x(&was, q))); }
            else if (space == 1) u = turn_x(&own, v);
            else if (space < 4) u = v;
            at = place_x(back, q);
            if (space != 3) { const M4 is = columns(e + 128); u = turn_x(back, xyz0(_mm_sub_ps(u, place_x(&is, q)))); }
            v = u;
        }
        put3(p + 16, at); put3(p + 32, v);
        WF(p + 28, ranged(j, s + 420));
        p[64] = p[65] = 0;
        const M4 ax = { turn_x(back, own.x), turn_x(back, own.y), turn_x(back, own.z), _mm_setzero_ps() };
        SQ(p, from_axes(&ax));
        const float most = clamp01(root(dot3(v, v)) * F32(0x3A83126E)) * 10.0f;
        const float x = between(&j->r, -most, most), y = between(&j->r, -most, most);
        put3(p + 44, _mm_setr_ps(x, y, between(&j->r, -most, most), 0));
        W32(p + 68, 0);
    }
    return 1;
}

/* ---- the whirl -------------------------------------------------------------------------------------------------- */
/* w: its middle, its width; the heights it is between */
static void whirl(J* j, const uint8_t* w, uint8_t* p)
{
    if (!(400.0f > RF(p + 40))) return;
    const F4 off = _mm_sub_ps(V3F(p + 16), V3F(w));
    const float x = lane(off, 0), y = lane(off, 1), z = lane(off, 2);
    const float far2 = x * x + y * y;
    if (!(RF(w + 12) > root(far2)) || RF(w + 16) > z || z > RF(w + 20)) return;
    p[65] = 0;
    const float k = inv(root(far2));
    const float out = between(&j->r, 500.0f, 800.0f), up = between(&j->r, 500.0f, 3000.0f);
    put3(p + 32, _mm_setr_ps(-y * k * out, x * k * out, up, 0));
    const float a = between(&j->r, 0.0f, F32(0x40C90FDA)), b = between(&j->r, 1.0f, F32(0x3FA66666));
    put3(p + 44, on_ball(a, b, F32(0x40C90FDA)));
}

/* ---- touching ---------------------------------------------------------------------------------------------------- */
/* m (rows of n) into its lower and upper part; `row` = which row was taken for each. 0 = there is no answer */
static int parts(float* m, uint8_t* row, uint32_t n)
{
    float scale[TOUCHES];
    for (uint32_t i = 0; i < n; i++) {
        float most = 0.0f;
        for (uint32_t k = 0; k < n; k++) { const float a = fabsf(m[i * n + k]); if (a > most) most = a; }
        scale[i] = 1.0f / most;
    }
    for (uint32_t c = 0; c < n; c++) {
        uint32_t best = c; float big = 0.0f;
        for (uint32_t i = 0; i < n; i++) {
            float v = m[i * n + c];
            for (uint32_t k = 0, e = i < c ? i : c; k < e; k++) v = ma1(-m[i * n + k], m[k * n + c], v);
            m[i * n + c] = v;
            if (i >= c) { const float a = scale[i] * fabsf(v); if (!(big > a)) { big = a; best = i; } }
        }
        if (best != c) {
            for (uint32_t k = 0; k < n; k++) { const float t = m[best * n + k]; m[best * n + k] = m[c * n + k]; m[c * n + k] = t; }
            scale[best] = scale[c];
        }
        row[c] = (uint8_t)best;
        if (!(big > 1.0e-4f)) return 0;
        const float k = 1.0f / m[c * n + c];
        for (uint32_t i = c + 1; i < n; i++) m[i * n + c] *= k;
    }
    return 1;
}
static void answer(const float* m, const uint8_t* row, uint32_t n, float* x)
{
    for (uint32_t i = 0; i < n; i++) {
        float v = x[row[i]]; x[row[i]] = x[i];
        for (uint32_t k = 0; k < i; k++) v = ma1(-m[i * n + k], x[k], v);
        x[i] = v;
    }
    for (uint32_t i = n; i-- > 0;) {
        float v = x[i];
        for (uint32_t k = i + 1; k < n; k++) v = ma1(-m[i * n + k], x[k], v);
        x[i] = v / m[i * n + i];
    }
}

/* how hard each point pushes, from 0 to its most, so that no point goes on into its plane: one point at a time is taken in
 * with those that already push, and the others give way as they reach an end of what they may do */
typedef struct { uint8_t at[TOUCHES]; uint32_t n; } Set;
static inline void join(Set* s, uint32_t i) { s->at[s->n++] = (uint8_t)i; }     /* each point is in one set at a time */
static inline void leave(Set* s, uint32_t k) { for (s->n--; k < s->n; k++) s->at[k] = s->at[k + 1]; }

static void solve(J* j)
{
    enum { NONE, FULL, ZERO, FROM_ZERO, FROM_FULL };
    const uint32_t n = j->touches;
    Set wait, held, zero, full;
    float speed[TOUCHES], x[TOUCHES], more[TOUCHES];
    wait.n = held.n = zero.n = full.n = 0;
    for (uint32_t i = 0; i < n; i++) { join(&wait, i); j->push[i] = 0.0f; speed[i] = j->touch[i].speed; }
    for (;;) {                                                          /* every turn takes one from those that wait */
        uint32_t pick = n; float low = -0.01f;
        for (uint32_t k = 0; k < wait.n; k++) if (low > speed[wait.at[k]]) { low = speed[wait.at[k]]; pick = k; }
        if (pick == n) return;
        const uint32_t took = wait.at[pick];
        leave(&wait, pick); join(&held, took);
        for (uint32_t tries = 0; tries < 10; tries++) {
            const uint32_t m = held.n;
            uint8_t row[TOUCHES];
            for (uint32_t a = 0; a < m; a++) {
                for (uint32_t b = 0; b < m; b++) j->lu[a * m + b] = j->pull[held.at[a] * n + held.at[b]];
                x[a] = -speed[held.at[a]];
            }
            if (!parts(j->lu, row, m)) break;
            answer(j->lu, row, m, x);
            for (uint32_t i = 0; i < n; i++) {
                float v = 0.0f;
                for (uint32_t a = 0; a < m; a++) v = ma1(j->pull[held.at[a] * n + i], x[a], v);
                more[i] = v;
            }
            float part = 1.0f; uint32_t what = NONE, which = 0;         /* as far as the first one that reaches an end */
            for (uint32_t a = 0; a < m; a++) {
                const uint32_t i = held.at[a]; const float most = j->touch[i].most;
                if (x[a] > 1.0e-4f) {
                    if (most < NO_END) { const float t = (most - j->push[i]) / x[a]; if (part > t) { part = t; what = FULL; which = a; } }
                } else if (-1.0e-4f > x[a]) { const float t = (0.0f - j->push[i]) / x[a]; if (part > t) { part = t; what = ZERO; which = a; } }
            }
            for (uint32_t k = 0; k < zero.n; k++) {
                const uint32_t i = zero.at[k];
                if (-1.0e-4f > more[i]) { const float t = -speed[i] / more[i]; if (part > t) { part = t; what = FROM_ZERO; which = k; } }
            }
            for (uint32_t k = 0; k < full.n; k++) {
                const uint32_t i = full.at[k];
                if (more[i] > 1.0e-4f) { const float t = -speed[i] / more[i]; if (part > t) { part = t; what = FROM_FULL; which = k; } }
            }
            if (0.0f > part) break;
            for (uint32_t a = 0; a < m; a++) j->push[held.at[a]] = ma1(part, x[a], j->push[held.at[a]]);
            for (uint32_t i = 0; i < n; i++) speed[i] = ma1(part, more[i], speed[i]);
            if (what == NONE) break;
            if (what == FULL) { join(&full, held.at[which]); leave(&held, which); }
            else if (what == ZERO) { join(&zero, held.at[which]); leave(&held, which); }
            else if (what == FROM_ZERO) { join(&held, zero.at[which]); leave(&zero, which); }
            else { join(&held, full.at[which]); leave(&full, which); }
        }
    }
}

/* a piece deeper than 1 in a plane is helped out: the speed for the way that is left */
static float way_out(float deep, float h)
{
    if (!(0.45f > deep)) {
        const float t = (deep - 0.45f) / 30.0f;
        if (!(h > t)) return 30.0f;
        h -= t; deep = 0.45f;
    }
    const float left = root(deep * 0.002f) - h;
    return left > 0.0f ? left * 1000.0f : 0.0f;
}
static void touching(J* j, float dt, float back, float was, float is, float v_was, float v_is, F4 arm, F4 way)
{
    if (j->touches >= TOUCHES) return;
    Touch* t = &j->touch[j->touches++];
    const float in = v_was > v_is ? v_was : v_is;
    t->weight = was > is ? clamp01((was + 1.0f) / (was - is)) : 1.0f;
    t->speed = ma1(back, in > 0.0f ? 0.0f : in, v_is);
    if (-1.0f > was) t->speed -= way_out(-1.0f - was, dt * 0.5f);
    t->most = NO_END; t->arm = arm; t->way = way; t->line = t->spin = _mm_setzero_ps();
}

typedef struct { F4 at, q, v, spin; } Body;

/* the piece p after its free step b: the planes it is in now push it out. `size`, `grows` are its size now and its change */
static void bounce(J* j, const uint8_t* s, uint8_t* p, Body* b, float age, float per_life, float dt, float size, float grows)
{
    const uint32_t planes = s[864]; const int32_t spots = (int32_t)R32(s + 596);
    const float most = RF(s + 432), least = RF(s + 428), thick = RF(s + 504);
    const F4 grow = V3F(s + 356);
    const float back = between(&j->r, RF(s + 480), RF(s + 484));
    /* one step ago (the original leaves the piece's own part of the size out here) */
    const float t0 = (age - dt) * per_life, raw = curve(t0, grow);
    float size0 = raw > most ? most : raw; size0 = size0 > least ? size0 : least;
    const float grows0 = size0 == raw ? ma1(t0 * 2.0f, lane(grow, 2), lane(grow, 1)) * per_life : 0.0f;
    const F4 at0 = V3F(p + 16), v0 = V3F(p + 32), w0 = V3F(p + 44);
    const M4 is = axes_of(b->q);
    j->touches = 0;
    if (spots > 0) {
        const M4 was = axes_of(LQ(p));
        for (int32_t i = 0; i < spots; i++) {
            const F4 spot = L3(s + HEAD + 16 * (uint32_t)i);
            const F4 out = turn_x(&is, spot), out0 = turn_x(&was, spot);
            const F4 arm = _mm_mul_ps(out, S(size)), arm0 = _mm_mul_ps(out0, S(size0));
            for (uint32_t k = 0; k < planes; k++) {
                const uint8_t* f = s + 832 + 16 * k; const F4 n = L3(f); const float d = RF(f + 12);
                const float gap = dot3(n, _mm_add_ps(b->at, arm)) - d;
                if (gap > 0.0f) continue;
                const F4 go0 = MX(out0, S(grows0), _mm_add_ps(v0, cross_x(w0, arm0)));
                const F4 go = MX(out, S(grows), _mm_add_ps(b->v, cross_x(b->spin, arm)));
                touching(j, dt, back, dot3(n, _mm_add_ps(at0, arm0)) - d, gap, dot3(go0, n), dot3(go, n), arm, n);
            }
        }
    } else if (!spots) {
        for (uint32_t k = 0; k < planes; k++) {
            const uint8_t* f = s + 832 + 16 * k; const F4 n = L3(f); const float d = RF(f + 12);
            const float gap = dot3(n, b->at) - d - thick * size;
            if (gap > 0.0f) continue;
            touching(j, dt, back, dot3(n, at0) - d - thick * size0, gap, ma1(-thick, grows0, dot3(n, v0)), ma1(-thick, grows, dot3(n, b->v)),
                     _mm_mul_ps(n, S(-(thick * size))), n);
        }
    }
    const uint32_t points = j->touches;
    if (!points) return;

    p[64] = 1;
    /* how easily the piece turns, in the effect's space */
    const F4 k = S(1.0f / (size * size));
    const M4 own = { _mm_mul_ps(k, L3(s + 528)), _mm_mul_ps(k, L3(s + 544)), _mm_mul_ps(k, L3(s + 560)), _mm_setzero_ps() };
    F4 rx = is.x, ry = is.y, rz = is.z, rw = _mm_setzero_ps();
    _MM_TRANSPOSE4_PS(rx, ry, rz, rw);
    const M4 ease = { turn_x(&is, turn_x(&own, rx)), turn_x(&is, turn_x(&own, ry)), turn_x(&is, turn_x(&own, rz)), _mm_setzero_ps() };
    float light = 1.0f;
    for (uint32_t i = 0; i < points; i++) {
        Touch* c = &j->touch[i];
        c->line = c->way; c->spin = turn_x(&ease, xyz0(cross_x(c->arm, c->way)));
        if (light > c->weight) light = c->weight;
    }
    const float rub = between(&j->r, RF(s + 488), RF(s + 492)), keep = 1.0f - light;

    F4 v, w, shift, twist;
    for (int again = 0;; again = 1) {
        const uint32_t n = j->touches;
        for (uint32_t r = 0; r < n; r++) for (uint32_t c = 0; c < n; c++) {
            const Touch *a = &j->touch[r], *o = &j->touch[c];
            j->pull[r * n + c] = dot3(o->way, _mm_add_ps(a->line, cross_x(a->spin, o->arm)));
        }
        solve(j);
        v = b->v; w = b->spin; shift = twist = _mm_setzero_ps();
        for (uint32_t i = 0; i < n; i++) {
            const Touch* c = &j->touch[i]; const F4 f = S(j->push[i]), g = S(j->push[i] * keep);
            v = MX(f, c->line, v); w = MX(f, c->spin, w);
            twist = MX(g, c->spin, twist); shift = MX(g, c->line, shift);
        }
        if (again || !(rub > 0.0f)) break;
        /* points that still slide rub, against their way and no more than a part of their push */
        for (uint32_t i = 0; i < points && j->touches < TOUCHES; i++) {
            const Touch* c = &j->touch[i];
            F4 slide = _mm_add_ps(v, cross_x(w, c->arm));
            slide = xyz0(MX(S(-dot3(slide, c->way)), c->way, slide));
            const float l = dot3(slide, slide);
            if (1.0f > l) continue;
            const F4 to = _mm_mul_ps(NEG(slide), S(unit_by(l)));
            Touch* o = &j->touch[j->touches++];
            *o = *c;
            o->way = o->line = to;
            o->spin = turn_x(&ease, xyz0(cross_x(c->arm, to)));
            o->speed = dot3(_mm_add_ps(b->v, cross_x(b->spin, c->arm)), to);
            o->most = j->push[i] * rub;
        }
        if (j->touches == points) break;                                /* nothing rubs: the answer stands */
    }
    if (lane(grow, 1) == 0.0f && lane(grow, 2) == 0.0f && 2.5f > root(dot3(v, v)) && 0.025f > root(dot3(w, w))) {
        v = w = _mm_setzero_ps();                                       /* it lies still from now on */
        p[65] = 1;
    }
    b->at = MX(S(dt), shift, b->at);
    b->q = turned(b->q, xyz0(_mm_mul_ps(twist, S(dt * 0.5f))));
    b->v = v; b->spin = w;
}

/* ---- all pieces ------------------------------------------------------------------------------------------------- */
/* (the job leaves 10 bytes of a piece where they are) */
static void trade(uint8_t* a, uint8_t* b)
{
    uint8_t t[72];
    if (a == b) return;
    memcpy(t, a, 72);
    memcpy(a, b, 66); memcpy(a + 68, b + 68, 4);
    memcpy(b, t, 66); memcpy(b + 68, t + 68, 4);
}

static void step(J* j, uint8_t* s, const uint8_t* w, const M4* back, uint8_t* pieces)
{
    const int32_t now = (int32_t)R32(s + 288);
    const uint32_t planes = s[864];
    const float dt = RF(s + 292), near_by = RF(s + 384), range = near_by - RF(s + 380), fade = 1.0f / (1.0f > range ? 1.0f : range);
    const F4 eye = place_x(back, L3(s + 272));
    const F4 grow = V3F(s + 356), show = V3F(s + 368);
    const float least = RF(s + 428), most = RF(s + 432), wide = RF(s + 500);
    const M4 fly = columns(s + 704), spin = columns(s + 768);
    F4 lo = S(F32(0x7F7FFFFF)), hi = S(F32(0xFF7FFFFF));
    uint32_t n = R32(s + 868), seen = 0;
    W32(s + 880, n);
    for (uint32_t i = 0; i < n; i++) {
        uint8_t* p = pieces + i * PIECE;
        while ((int32_t)R32(p + 60) <= now && i < n) trade(p, pieces + --n * PIECE);
        if (i >= n) break;
        const uint32_t birth = R32(p + 56);
        const float life = (float)(int32_t)(R32(p + 60) - birth) * F32(0x3A360B60);
        const float per_life = inv(life), age = (float)(int32_t)((uint32_t)now - birth) * F32(0x3A360B60), t = age * per_life;
        const float raw = curve(t, grow);
        float size = raw > most ? most : raw; size = size > least ? size : least;
        const float grows = size == raw ? ma1(t * 2.0f, lane(grow, 2), lane(grow, 1)) * per_life : 0.0f;
        size *= RF(p + 28);
        if (w) whirl(j, w, p);
        if (!p[65]) {
            F4 v = V3F(p + 32), r = V3F(p + 44), q = LQ(p);
            r = place_x(&spin, r); v = place_x(&fly, v);
            const F4 at = MX(v, S(dt), V3F(p + 16));
            if (!(1.0e-8f > dot3(r, r))) q = turned(q, xyz0(_mm_mul_ps(r, S(dt * 0.5f))));
            p[64] = 0;
            Body b = { at, q, v, r };
            if (planes) bounce(j, s, p, &b, age, per_life, dt, size, grows);
            put3(p + 16, b.at); SQ(p, b.q); put3(p + 32, b.v); put3(p + 44, b.spin);
        }
        if ((int32_t)birth > now) continue;                  /* not yet */

        const F4 at = V3F(p + 16), off = _mm_sub_ps(at, eye);
        const float near_part = clamp01((near_by - root(dot3(off, off))) * fade);
        const float strength = clamp01(curve(t, show)) * near_part, round = wide * size;
        int gone = F32(0x3B808081) > near_part;
        for (uint32_t k = 0; k < 4; k++) { const uint8_t* f = s + 160 + 16 * k; gone |= 0.0f > dot3(L3(f), at) - RF(f + 12) + round; }
        if (gone) { if (!(0.5f > t)) W32(p + 60, (uint32_t)now); continue; }     /* old and out of sight: it goes */
        if (F32(0x3B808081) > strength) continue;

        hi = _mm_max_ps(hi, _mm_add_ps(at, S(round))); lo = _mm_min_ps(lo, _mm_sub_ps(at, S(round)));
        const Nine e = nine(LQ(p));
        float x[4], y[4], z[4];
        _mm_storeu_ps(x, e.x); _mm_storeu_ps(y, e.y); _mm_storeu_ps(z, e.z);
        uint8_t* o = j->out + seen++ * INST;
        W32(o, axis(y[0], x[1], z[2])); W32(o + 4, axis(z[0], y[1], x[2]));
        memcpy(o + 8, p + 16, 12);
        W16(o + 20, to_half(size)); W16(o + 22, to_half(strength));
    }
    if (seen) { put3(s + 608, lo); put3(s + 620, hi); }
    else for (int i = 0; i < 3; i++) { W32(s + 608 + 4 * i, 0x7FFFFFFF); W32(s + 620 + 4 * i, 0xFFFFFFFF); }
    W32(s + 868, n); W32(s + 884, seen);
}

static int run_job(wws_njob* nj)
{
    static FX_TLS J* s_j;
    J* j = s_j;
    if (!j) { j = s_j = (J*)calloc(1, sizeof *j); if (!j) return io_decline(nj, IO_MEM, 0, sizeof *j); }
    GUARD_ON(j, in); GUARD_ON(j, out); GUARD_ON(j, touch); GUARD_ON(j, push);
    if (!nj->params || nj->params_len < 4) return io_decline(nj, IO_PARAM, 0, nj->params_len);
    const uint32_t state = R32(nj->params);
    uint8_t* s = (uint8_t*)(((uintptr_t)j->in + 15) & ~(uintptr_t)15);
    const uint32_t have = io_gather(nj, 1, s, IN_BYTES);
    if (!have) return 0;
    if (have < HEAD || (state & 15)) return io_decline(nj, IO_SIZE, state, have);
    /* what follows the effect: places to throw from, the emitter and its mesh, the main thread's list, the whirl, the pieces */
    const uint32_t spots = R32(s + 596), n_new = R32(s + 888), n = R32(s + 868);
    uint32_t at = HEAD;
    if ((int32_t)spots > 0) { if (spots > IN_BYTES / 16) return io_decline(nj, IO_SIZE, spots, have); at += 16 * spots; }
    const uint32_t emitter = at;
    if (n_new) {
        at += EMITTER + 16 * R16(s + 460);
        at = (at + 12 * R16(s + 462) + 15) & ~15u;
    }
    if (R32(s + 896)) return io_decline(nj, FB_LIST_IN, R32(s + 896), n_new);
    const uint32_t w = at;
    if (s[865]) at += 32;
    if (at > have || s[864] > 2) return io_decline(nj, IO_SIZE, at, have);
    const uint32_t room = (IN_BYTES - at) / PIECE;
    if (n > room || n_new > room - n || at + n * PIECE > have) return io_decline(nj, IO_SIZE, n, n_new);
    if (!io_cursor(nj, R32(s + 296)) || !io_cursor(nj, R32(s + 304))) return io_decline(nj, IO_EA, R32(s + 296), R32(s + 304));

    uint8_t* pieces = s + at;
    const M4 back = inverse(s + 640);
    for (uint32_t i = 0; i < 4; i++) plane_in(s + 160 + 16 * i, s + 640, &back);
    for (uint32_t i = 0; i < s[864]; i++) plane_in(s + 832 + 16 * i, s + 640, &back);
    rnd_seed(&j->r, R32(s + 632));
    if (n_new) {
        nobodys(pieces + n * PIECE, n_new, 0);
        if (!throw_new(j, s, s + emitter, &back, pieces + n * PIECE, n_new)) return io_decline(nj, FB_EMITTER, R32(s + 436), R32(s + 440));
        W32(s + 868, n + n_new); W32(s + 888, 0);
    }
    step(j, s, s[865] ? s + w : NULL, &back, pieces);

    const uint32_t size = R32(s + 884) * INST, all = R32(s + 880) * PIECE;
    const uint32_t inst = take(nj, R32(s + 296), R32(s + 300), (size + 15) & ~15u), keep = take(nj, R32(s + 304), R32(s + 308), all);
    W32(s + 876, inst); W32(s + 872, keep);
    nj->put(nj, state, s + OUT_AT, 0x130, NULL);
    if (keep) {
        nobodys(j->loose + n * PIECE, n_new, 1);
        for (uint32_t o = 0; o < all; o += 0x4000) nj->put(nj, keep + o, pieces + o, all - o < 0x4000 ? all - o : 0x4000, j->loose + o);
        nobodys(j->loose + n * PIECE, n_new, 0);
    }
    if (inst) put_open(nj, inst, j->out, size);
    return 1;
}
static int run206(wws_njob* nj) { return run_spu_floats(nj, run_job); }

#ifdef J6_V3
const wws_nmod wws_nmod_206_v3 = { 206, "debris", run206, NULL, s_reasons, 0x2u, 0 };
#else
const wws_nmod wws_nmod_206 = { 206, "debris", run206, NULL, s_reasons, 0x2u, 0 };
#endif

#pragma clang attribute pop
