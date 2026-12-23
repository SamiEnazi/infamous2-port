/* job224.c -- job module 224 (jobmod_d336aee1c8e6_e2bd8, places: who is to walk or drive where around the player) as one PC
 * function (wws_njob.h): no SPU, no local store, no DMA, no channels.
 *
 * One job: the paths (pavements, lanes) near the view are cut to the ring in which new people may appear; who is too far away is
 * marked gone; new ones are put on random places of the paths, of the kind that is missing most there, and pushed apart.
 * Read by: the game's population code, which makes and removes the people.
 *
 * Buffer set 1, a list: the header, what follows it one after the other (counts in the header); set 2 is only work memory.
 *   header +0x00 the view's direction, +0x30 its place, +0x40 how many inner planes, +0x44 outer planes, +0x48 zones, +0x4C shares,
 *     +0x50 paths, +0x54 places at most, +0x58 places now, +0x5C places for the whole ring, +0x60 (0) leave out what is inside the
 *     inner planes, +0x68 where the header goes back to, +0x6C (out) how many path pieces
 *   zone (16 bytes, from +0x70) +0 number, +4 how full, +8 the end of its shares
 *   share (8 bytes) +0 kind, +4 part
 *   plane (16 bytes, from a multiple of 16 on) the inner ones, then the outer ones; turned and moved with the view
 *   path (80 bytes) +0x00 its place (4 columns), +0x40 its points (16 bytes each), +0x44 its pieces (two point numbers, the zone),
 *     +0x48, +0x4A how many points and pieces, +0x4C its number
 *   an address for each place
 * place (32 bytes) +0 where, +16 0 new, 1 gone, else in use, +20 kind, +24, +28 the path and piece it is on (-1 none)
 *
 * Differences from the SPU job: plain IEEE floats, true divisions and square roots; the view's own axes, which are at right
 * angles, are not inverted as a matrix. PS3_NATIVE_J224=0: off (the SPU job runs). */
#include "fx_core.h"
#include <float.h>

static const char* const s_reasons[] = { IO_REASONS, NULL };

#define HEAD 0x70u
#define ZONE 16u
#define SHARE 8u
#define PATH 80u
#define PLACE 32u
#define IN_BYTES 0x40000u              /* the SPU job has 256 KB for everything */
#define PLACES_MAX 1024u
#define PIECES_MAX 4096u
#define PLANES_MAX 256u
#define ZONES_MAX 1024u
#define KINDS_MAX 256u

#define GONE_FAR 250.0f                /* this far outside the outer planes: gone */
#define EDGE 1.0f                      /* the planes' thickness when a piece is cut */
#define PER_LENGTH 0.005f              /* new ones on a piece, by its length: 1 in 200 */
#define APART 80.0f
#define BESIDE 150.0f                  /* so far beside the path */

typedef struct {
    F4 a, b;
    float from, to, in_from, in_to, length, open, weight;
    int32_t count;
    uint32_t zone, path, piece;
} Piece;
typedef struct { uint32_t n; int32_t total; uint32_t kind[KINDS_MAX]; GUARD(kind) float part[KINDS_MAX]; GUARD(part) } Kinds;
typedef struct {
    uint8_t in[IN_BYTES + 64];
    GUARD(in)
    uint8_t place[PLACES_MAX * PLACE];
    GUARD(place)
    Piece piece[PIECES_MAX];
    GUARD(piece)
    F4 inner[PLANES_MAX];
    GUARD(inner)
    F4 outer[PLANES_MAX];
    GUARD(outer)
    F4 push[PLACES_MAX];
    GUARD(push)
    float pushes[PLACES_MAX];
    GUARD(pushes)
    float open[ZONES_MAX];
    GUARD(open)
    Kinds wanted, there;
    Rnd r;
} J;

/* ---- how many of which kind ------------------------------------------------------------------------ */

static inline int32_t whole(float v) { return _mm_cvttss_si32(_mm_set_ss(v)); }    /* any v: never undefined */
static int add_kind(Kinds* k, uint32_t kind, float part)
{
    for (uint32_t i = 0; i < k->n; i++) if (k->kind[i] == kind) { k->part[i] += part; return 1; }
    if (k->n == KINDS_MAX) return 0;
    k->kind[k->n] = kind; k->part[k->n++] = part;
    return 1;
}
static void to_parts(Kinds* k)                          /* so that they add up to 1 */
{
    float sum = 0;
    for (uint32_t i = 0; i < k->n; i++) sum += k->part[i];
    sum = sum < F32(0x3A83126E) ? F32(0x3A83126E) : sum;
    float f = 1.0f / sum;
    if (f * sum == 1.0f) f *= 0x1.fffffep-1f;           /* never quite: many() of 2 of 2 is 1 in the game, as of 3 of 3 2 */
    for (uint32_t i = 0; i < k->n; i++) k->part[i] *= f;
}
static int32_t many(const Kinds* k, uint32_t kind)
{
    for (uint32_t i = 0; i < k->n; i++) if (k->kind[i] == kind) return whole((float)k->total * k->part[i]);
    return 0;
}
/* the kind most are missing of: by chance, each by how many; if none is missing the one that is least over */
static uint32_t missing_kind(J* j, const uint8_t* share, uint32_t n)
{
    uint32_t sum = 0;
    int32_t most = INT32_MIN;
    uint32_t pick = 0xFFFFFFFFu, best = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t kind = R32(share + i * SHARE);
        const int32_t d = (int32_t)((uint32_t)many(&j->wanted, kind) - (uint32_t)many(&j->there, kind));
        if (d > 0) { sum += (uint32_t)d; if ((uint32_t)d > rnd30(&j->r) % (sum ? sum : 1)) pick = kind; }
        if (d > most) { most = d; best = kind; }
    }
    return pick != 0xFFFFFFFFu ? pick : best;
}

/* ---- planes ---------------------------------------------------------------------------------------- */

static inline F4 flat(F4 v) { return _mm_blend_ps(v, _mm_setzero_ps(), 4); }
static inline float flat_length(F4 v) { const float f[2] = { lane(v, 0), lane(v, 1) }; return root(f[0] * f[0] + f[1] * f[1]); }
static inline F4 up_cross(F4 v) { return _mm_setr_ps(-lane(v, 1), lane(v, 0), 0, 0); }
static inline float beyond(F4 plane, F4 p) { return dot3(plane, p) - lane(plane, 3); }

/* the planes are given in the view's axes: ahead (level), beside, up */
static void planes_in(const uint8_t* h, const uint8_t* s, uint32_t n, F4* out)
{
    const F4 d = flat(L3(h)), at = L3(h + 0x30), ahead = unit(d, _mm_setr_ps(1, 0, 0, 0)), beside = up_cross(ahead);
    const F4 up = _mm_setr_ps(0, 0, 1, 0);
    for (uint32_t i = 0; i < n; i++) {
        const F4 p = LQ(s + i * 16);
        const F4 v = MA(up, Z(p), MA(beside, Y(p), _mm_mul_ps(ahead, X(p))));
        const F4 w = with_w(v, lane(p, 3) + dot3(v, at));
        const float l2 = dot3(v, v);
        out[i] = l2 > F32(0x0DA2425F) ? _mm_mul_ps(w, S(1.0f / root(l2))) : w;
    }
}
/* the part of a -> b inside all the planes */
static int inside_part(F4 a, F4 b, const F4* plane, uint32_t n, float* from, float* to)
{
    float t0 = 0.0f, t1 = 1.0f;
    for (uint32_t i = 0; i < n; i++) {
        const float da = beyond(plane[i], a), db = beyond(plane[i], b);
        if (da > EDGE && db > EDGE) return 0;
        if (EDGE > da && EDGE > db) continue;
        const float t = inv(da - db) * da;
        if (da < 0.0f) { if (t1 > t) t1 = t; }
        else if (t > t0) t0 = t;
    }
    if (!(t1 > t0)) return 0;
    *from = t0; *to = t1;
    return 1;
}

/* ---- the paths ------------------------------------------------------------------------------------- */

static int32_t zone_of(const uint8_t* zone, uint32_t n, uint32_t number)
{
    for (uint32_t i = 0; i < n; i++) if (R32(zone + i * ZONE) == number) return (int32_t)i;
    return -1;
}

static uint32_t pieces_in(wws_njob* nj, J* j, const uint8_t* path, uint32_t paths, uint32_t* count)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < paths; i++, path += PATH) {
        const int32_t np = (int16_t)R16(path + 0x48), ne = (int16_t)R16(path + 0x4A);
        if (ne <= 0) continue;
        const uint32_t pe = R32(path + 0x44), pp = R32(path + 0x40);
        if (np <= 0 || (uint32_t)ne > PIECES_MAX - n) return IO_SIZE;
        const uint8_t *e = nj->read(nj, pe, (uint32_t)ne * 8), *p = nj->read(nj, pp, (uint32_t)np * 16);
        if (!e || !p) return IO_EA;
        const M4 m = columns(path);
        for (int32_t k = 0; k < ne; k++, e += 8) {
            const uint32_t i0 = R16(e), i1 = R16(e + 2);
            if (i0 >= (uint32_t)np || i1 >= (uint32_t)np) return IO_SIZE;
            Piece* s = &j->piece[n++];
            s->a = place(&m, LQ(p + i0 * 16)); s->b = place(&m, LQ(p + i1 * 16));
            s->from = 0.0f; s->to = s->in_from = s->in_to = 1.0f;
            s->length = flat_length(_mm_sub_ps(s->a, s->b));
            s->count = 0; s->zone = R32(e + 4); s->path = R32(path + 0x4C); s->piece = (uint32_t)k;
        }
    }
    *count = n;
    return 0;
}

/* cut to the ring; how long what is left is, all told and by how full it is to be, and the kinds wanted there */
static uint32_t cut(J* j, uint8_t* h, const uint8_t* zone, const uint8_t* share, uint32_t* count, float* weight, float* full)
{
    const uint32_t zones = R32(h + 0x48), in_n = R32(h + 0x40), out_n = R32(h + 0x44);
    float all = 0, nowhere = 0, sum = 0, f = 0;
    uint32_t kept = 0;
    memset(j->open, 0, zones * 4);
    for (uint32_t i = 0; i < *count; i++) {
        Piece* s = &j->piece[i];
        if (!inside_part(s->a, s->b, j->outer, out_n, &s->from, &s->to)) continue;
        float open = s->to - s->from, w = 1.0f;
        const float l = open * s->length;
        const int32_t z = zone_of(zone, zones, s->zone);
        if (z >= 0) { j->open[z] += l; w = RF(zone + (uint32_t)z * ZONE + 4); } else nowhere += l;
        all += l;
        if (!h[0x60] && inside_part(s->a, s->b, j->inner, in_n, &s->in_from, &s->in_to)) open -= s->in_to - s->in_from;
        s->open = open; s->weight = open * w * s->length;
        sum += s->weight;
        if (open != 0.0f) { if (kept != i) j->piece[kept] = *s; kept++; }
    }
    *count = kept; *weight = sum; *full = 0;
    if (!zones || !(all > 0.0f)) return 0;
    nowhere *= 1.0f / (all * (float)(int32_t)zones);
    const float per = 1.0f / all;
    for (uint32_t i = 0, k = 0; i < zones; i++, zone += ZONE) {
        f += (per * j->open[i] + nowhere) * RF(zone + 4);
        for (; (int32_t)k < (int32_t)R32(zone + 8); k++)
            if (!add_kind(&j->wanted, R32(share + k * SHARE), RF(share + k * SHARE + 4) * f)) return IO_SIZE;
    }
    to_parts(&j->wanted);
    j->wanted.total = (int32_t)R32(h + 0x5C);
    *full = f;
    return 0;
}

/* ---- the places ------------------------------------------------------------------------------------ */

static float from_piece(F4 p, const Piece* s)
{
    const F4 d = flat(_mm_sub_ps(s->b, s->a));
    const float l2 = dot3(d, d), t = F32(0x38D1B717) > l2 ? 0.0f : clamp01(dot3(flat(_mm_sub_ps(p, s->a)), d) / l2);
    return flat_length(_mm_sub_ps(p, MX(d, S(t), s->a)));
}

static int old_places(J* j, uint32_t n, uint32_t planes, uint32_t pieces)
{
    for (uint32_t i = 0; i < n; i++) {
        uint8_t* q = j->place + i * PLACE;
        const F4 p = LQ(q);
        uint32_t k = 0;
        while (k < planes && !(beyond(j->outer[k], p) > GONE_FAR)) k++;
        if (k < planes) { W32(q + 16, 1); continue; }
        if (!add_kind(&j->there, R32(q + 20), 1.0f)) return 0;
        j->there.total++;
        float best = FLT_MAX;
        Piece* at = NULL;
        for (uint32_t s = 0; s < pieces; s++) {
            const float d = from_piece(p, &j->piece[s]);
            if (best > d) { best = d; at = &j->piece[s]; }
        }
        if (at) at->count++;
        W32(q + 24, at ? at->path : 0xFFFFFFFFu); W32(q + 28, at ? at->piece : 0xFFFFFFFFu);
    }
    to_parts(&j->there);
    return 1;
}

static uint32_t new_places(J* j, const uint8_t* h, uint32_t n, const uint8_t* zone, const uint8_t* share, uint32_t pieces, float weight, float full)
{
    const uint32_t zones = R32(h + 0x48);
    int32_t want = whole((float)(int32_t)R32(h + 0x5C) * full);
    if (want > (int32_t)PLACES_MAX * 2) want = (int32_t)PLACES_MAX * 2;
    const int32_t room = (int32_t)R32(h + 0x54) - (int32_t)n;
    for (uint32_t i = 0; i < n && want > 0; i++) want -= R32(j->place + i * PLACE + 16) != 1;
    if (want > room) want = room;
    if (!pieces) return n;
    for (; want > 0; want--) {
        float x = weight * rnd01(&j->r);
        Piece* s = j->piece;
        for (uint32_t i = 1; i < pieces && !(s->weight > x); i++) x -= s++->weight;
        if (whole(s->weight * PER_LENGTH) <= s->count) continue;
        s->count++;
        float t = inv(s->weight) * (s->open * x) + s->from;
        if (!(s->in_from > t)) t += s->in_to - s->in_from;
        const F4 d = _mm_sub_ps(s->b, s->a), at = MX(d, S(t), s->a);
        uint32_t kind = 0xFFFFFFFFu;
        if (zones) {
            int32_t z = s->zone == 0xFFFFFFFFu ? -1 : zone_of(zone, zones, s->zone);
            if (z < 0) z = (int32_t)(rnd30(&j->r) % zones);
            const uint32_t first = z ? R32(zone + (uint32_t)z * ZONE - 8) : 0, end = R32(zone + (uint32_t)z * ZONE + 8);
            kind = missing_kind(j, share + first * SHARE, end > first ? end - first : 0);
        }
        const F4 side = up_cross(d);
        const float l2 = dot3(side, side);
        const F4 beside = l2 > F32(0x0DA2425F) ? _mm_mul_ps(side, S(1.0f / root(l2))) : _mm_setr_ps(1, 0, 0, 0);
        uint8_t* q = j->place + n++ * PLACE;
        SQ(q, MX(beside, MX(S(2 * BESIDE), S(rnd01(&j->r)), S(-BESIDE)), at));
        W32(q + 16, 0); W32(q + 20, kind); W32(q + 24, s->path); W32(q + 28, s->piece);
    }
    return n;
}

/* the new ones, which are the last, away from each other and from the others, but not into the inner planes */
static void push_apart(J* j, uint32_t n, uint32_t planes)
{
    uint32_t first = n;
    while (first && !R32(j->place + (first - 1) * PLACE + 16)) first--;
    const uint32_t fresh = n - first;
    for (int pass = 1; fresh && pass < 4; pass++) {
        const float part = 1.0f / (float)pass;
        int any = 0;
        memset(j->push, 0, fresh * sizeof j->push[0]);
        memset(j->pushes, 0, fresh * sizeof j->pushes[0]);
        for (uint32_t i = first; i < n; i++)
            for (uint32_t k = 0; k < i; k++) {
                const uint8_t* q = j->place + k * PLACE;
                if (R32(q + 16) == 1) continue;
                const F4 d = flat(_mm_sub_ps(LQ(j->place + i * PLACE), LQ(q)));
                const float l2 = dot3(d, d), l = root(l2);
                if (!(APART > l)) continue;
                const F4 way = l2 > F32(0x0DA2425F) ? _mm_mul_ps(d, S(1.0f / l)) : _mm_setr_ps(1, 0, 0, 0);
                F4 v = _mm_mul_ps(way, S(part * (APART - l)));
                any = 1;
                if (k >= first) {
                    v = _mm_mul_ps(v, S(0.5f));
                    j->push[k - first] = _mm_sub_ps(j->push[k - first], v); j->pushes[k - first] += 1.0f;
                }
                j->push[i - first] = _mm_add_ps(j->push[i - first], v); j->pushes[i - first] += 1.0f;
            }
        if (!any) return;
        for (uint32_t i = 0; i < fresh; i++) {
            if (j->pushes[i] == 0.0f) continue;
            uint8_t* q = j->place + (first + i) * PLACE;
            F4 p = MX(S(1.0f / j->pushes[i]), j->push[i], LQ(q));
            float best = -FLT_MAX;
            uint32_t k = 0, at = 0;
            for (; k < planes; k++) {
                const float g = beyond(j->inner[k], p);
                if (g > best) { best = g; at = k; }
                if (g > 0.0f) break;
            }
            if (planes && k == planes) p = _mm_sub_ps(p, _mm_mul_ps(S(best), j->inner[at]));
            SQ(q, p);
        }
    }
}

/* ---- the job --------------------------------------------------------------------------------------- */

static int run_job(wws_njob* nj)
{
    static FX_TLS J* s_j;
    J* j = s_j;
    if (!j) {
        j = s_j = (J*)(((uintptr_t)malloc(sizeof *j + 16) + 15) & ~(uintptr_t)15);
        if ((uintptr_t)j < 16) { s_j = NULL; return io_decline(nj, IO_MEM, 0, sizeof *j); }
    }
    GUARD_ON(j, in); GUARD_ON(j, place); GUARD_ON(j, piece); GUARD_ON(j, inner); GUARD_ON(j, outer); GUARD_ON(j, push); GUARD_ON(j, pushes);
    GUARD_ON(j, open); GUARD_ON(&j->wanted, kind); GUARD_ON(&j->wanted, part); GUARD_ON(&j->there, kind); GUARD_ON(&j->there, part);
    uint8_t* h = (uint8_t*)(((uintptr_t)j->in + 15) & ~(uintptr_t)15);
    const uint32_t have = io_gather(nj, 1, h, IN_BYTES);
    if (!have) return 0;
    if (have < HEAD) return io_decline(nj, IO_SIZE, nj->buf[1].ea, have);
    const uint32_t in_n = R32(h + 0x40), out_n = R32(h + 0x44), zones = R32(h + 0x48), shares = R32(h + 0x4C);
    const uint32_t paths = R32(h + 0x50), room = R32(h + 0x54), to = R32(h + 0x68);
    uint32_t n = R32(h + 0x58);
    if (in_n > PLANES_MAX || out_n > PLANES_MAX || zones > ZONES_MAX || shares > IN_BYTES / SHARE || paths > IN_BYTES / PATH ||
        room > PLACES_MAX || n > PLACES_MAX) return io_decline(nj, IO_SIZE, in_n << 16 | out_n, room);
    const uint32_t share = HEAD + zones * ZONE, plane = (share + shares * SHARE + 15) & ~15u, path = plane + (in_n + out_n) * 16;
    const uint32_t where = path + paths * PATH;
    if (where + (n > room ? n : room) * 4 > have) return io_decline(nj, IO_SIZE, where, have);
    for (uint32_t i = 0; i < zones; i++) if (R32(h + HEAD + i * ZONE + 8) > shares) return io_decline(nj, IO_SIZE, i, shares);
    if (to & 15) return io_decline(nj, IO_EA, to, HEAD);
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t ea = R32(h + where + i * 4);
        const uint8_t* s = nj->read(nj, ea, PLACE);
        if (!s) return io_decline(nj, IO_EA, ea, PLACE);
        memcpy(j->place + i * PLACE, s, PLACE);
    }

    rnd_seed(&j->r, 1);
    j->wanted.n = j->there.n = 0; j->wanted.total = j->there.total = 0;
    planes_in(h, h + plane, in_n, j->inner);
    planes_in(h, h + plane + in_n * 16, out_n, j->outer);
    uint32_t pieces = 0;
    float weight, full;
    uint32_t why = pieces_in(nj, j, h + path, paths, &pieces);
    if (!why) why = cut(j, h, h + HEAD, h + share, &pieces, &weight, &full);
    if (!why && !old_places(j, n, out_n, pieces)) why = IO_SIZE;
    if (why) return io_decline(nj, why, pieces, paths);
    n = new_places(j, h, n, h + HEAD, h + share, pieces, weight, full);
    push_apart(j, n, in_n);

    for (uint32_t i = 0; i < n; i++) {
        const uint32_t ea = R32(h + where + i * 4);
        if (ea & 15) return io_decline(nj, IO_EA, ea, PLACE);
    }
    W32(h + 0x58, n); W32(h + 0x6C, pieces);
    for (uint32_t i = 0; i < n; i++) nj->put(nj, R32(h + where + i * 4), j->place + i * PLACE, PLACE, NULL);
    nj->put(nj, to, h, HEAD, NULL);
    return 1;
}
static int run224(wws_njob* nj) { return run_spu_floats(nj, run_job); }

const wws_nmod wws_nmod_224 = { 224, "places", run224, NULL, s_reasons, 0x2u, 0 };

#pragma clang attribute pop
