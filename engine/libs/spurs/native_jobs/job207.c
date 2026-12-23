/* job207.c -- job module 207 (jobmod_6763851e4f29_e1980, streaks: effects of flat pieces that stay where they began) as one
 * PC function (wws_njob.h): no SPU, no local store, no DMA, no channels.
 *
 * One job: one such effect for one frame. It makes the new pieces its emitters want, drops the ones whose time is over (and,
 * if so set, the ones no longer seen), and builds a sprite for each that is left.
 * Read by: the pieces and the state by the same effect's job next frame (and the game), the sprites by the draw lists.
 *
 * Parameters: +0 where the state goes (48 bytes, the header's +0x1F0 .. +0x21F), +4 where the pieces go.
 * Buffer set 1, a list: the header (544 bytes), a 64 x 36 table of light colours when +0x7C is set, the emitters (144 bytes
 * each, +0x21C bytes of them), the pieces.
 *   header +0x00 .. +0x97 the fades by the light table and by depth (fx_core.h), +0xA0 the 4 side planes of the view, +0x110
 *     the eye, +0x120 the time, +0x128, +0x12C the cursor and the end of the sprites' memory, +0x164 the size over the time,
 *     +0x170 the strength over the time, +0x17C, +0x180 the fade by distance, +0x19C, +0x1A0 how long, +0x1A4, +0x1A8 how
 *     big, +0x1AC, +0x1B0 the size's limits, +0x1E0 turns a second, +0x1E4, +0x1E8 the age and the distance to which
 *     one is kept unseen, +0x1EC drop the unseen, +0x1ED turn on and on, +0x1EE begin at any turn, +0x1F0 the box,
 *     +0x208 the random seed, +0x20C how many, +0x210 how many new, +0x214 the sprites, +0x218 where, +0x21C see above
 *   emitter +0x00 its place (4 columns), +0x40 how many new, +0x50 the first one's place, +0x60 a step, +0x70 when, +0x74 a step
 *   piece (36 bytes) +0 place, +12 its turn, +16 when it began, +20 how long it lasts, +24, +30 its two sides (3 halves each)
 *   sprite (28 bytes) +0 place, +12 a side (halves), +18 strength, +20 the other side, +26 its turn (0 .. 1)
 *
 * Differences from the SPU job: plain IEEE floats, true divisions and square roots. PS3_NATIVE_J207=0: off (the SPU job runs).
 * job207_v3.c compiles this file again for AVX2 + FMA3. */
#ifdef J7_V3
#define FX_V3 1
#endif
#include "fx_core.h"

static const char* const s_reasons[] = { IO_REASONS, NULL };

#define HEAD 544u
#define EMITTER 144u
#define PIECE 36u
#define SPRITE 28u
#define IN_BYTES 0x40000u              /* the SPU job has 76 KB and 24 KB */

typedef struct {
    uint8_t in[IN_BYTES + 64];
    GUARD(in)
    uint8_t out[IN_BYTES / PIECE * SPRITE + 64];
    GUARD(out)
    Rnd r;
} J;

static inline void put_half3(uint8_t* p, F4 v, uint32_t fourth)
{
    uint8_t b[16];
    _mm_storeu_si128((I4*)b, to_half4(v));
    W16(b + 6, fourth);
    memcpy(p, b, 8);
}
static inline F4 get_half3(const uint8_t* p) { return _mm_setr_ps(from_half(R16(p)), from_half(R16(p + 2)), from_half(R16(p + 4)), 0); }

static uint32_t begin_new(J* j, const uint8_t* h, const uint8_t* e, const uint8_t* end, uint8_t* p, uint32_t room)
{
    uint32_t made = 0;
    for (; e < end; e += EMITTER) {
        const int32_t n = (int32_t)R32(e + 0x40);
        if (n <= 0) continue;
        if ((uint32_t)n > room - made) return 0xFFFFFFFFu;
        const M4 m = columns(e);
        const F4 at0 = LQ(e + 0x50), step = LQ(e + 0x60);
        const uint32_t now = R32(h + 0x120) + (uint32_t)_mm_cvttss_si32(_mm_set_ss(RF(e + 0x70) * TICKS + 0.5f));
        const float later = RF(e + 0x74) * TICKS;
        for (int32_t i = 0; i < n; i++, p += PIECE) {
            const float life = between(&j->r, RF(h + 0x19C), RF(h + 0x1A0));
            W32(p + 16, now + (uint32_t)_mm_cvttss_si32(_mm_set_ss((float)i * later + 0.5f)));
            WF(p + 20, life > 0.0f ? life : 0.0f);
            WF(p + 12, h[0x1EE] ? rnd01(&j->r) : 0.0f);
            const F4 size = S(between(&j->r, RF(h + 0x1A4), RF(h + 0x1A8)));
            float f[4]; _mm_storeu_ps(f, place(&m, MX(S((float)i), step, at0)));
            WF(p, f[0]); WF(p + 4, f[1]); WF(p + 8, f[2]);
            uint8_t a[16], b[16];
            _mm_storeu_si128((I4*)a, to_half4(_mm_mul_ps(size, m.x)));
            _mm_storeu_si128((I4*)b, to_half4(_mm_mul_ps(size, m.y)));
            memcpy(p + 24, a, 6); memcpy(p + 30, b, 6);
        }
        made += (uint32_t)n;
    }
    return made;
}

/* the pieces in place, the sprites into v; how many are left */
static uint32_t step(uint8_t* h, const uint8_t* table, uint8_t* parts, uint32_t count, uint8_t* v)
{
    const F4 eye = L3(h + 0x110), size_k = L3(h + 0x164), strength_k = L3(h + 0x170);
    const float near1 = RF(h + 0x17C), span = RF(h + 0x180) - near1, inv_span = 1.0f / (span > 1.0f ? span : 1.0f);
    const float small = RF(h + 0x1AC), big = RF(h + 0x1B0), turns = RF(h + 0x1E0), keep_age = RF(h + 0x1E4), keep_far = RF(h + 0x1E8);
    const uint32_t now = R32(h + 0x120);
    const int table_on = h[0x7C] != 0, depth_on = h[0x7D] != 0, drop_unseen = h[0x1EC] != 0, on_and_on = h[0x1ED] != 0;
    F4 px = LQ(h + 0xA0), py = LQ(h + 0xB0), pz = LQ(h + 0xC0), pw = LQ(h + 0xD0);
    _MM_TRANSPOSE4_PS(px, py, pz, pw);
    F4 box_lo = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF)), box_hi = _mm_castsi128_ps(_mm_set1_epi32(-1));
    uint32_t kept = 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t* q = parts + i * PIECE;
        const float age = (float)(int32_t)(now - R32(q + 16)) * F32(0x3A360B60), life = RF(q + 20);
        if (!(life > age)) continue;
        const float t = age / life;
        float size = curve(t, size_k);
        size = size > big ? big : size; size = size > small ? size : small;
        const F4 pos = L3(q), from_eye = _mm_sub_ps(pos, eye), side = _mm_mul_ps(S(size), get_half3(q + 24));
        const float dist = root(dot3(from_eye, from_eye)), radius = root(dot3(side, side)) * F32(0x3F3504F3);
        float strength = clamp01(curve(t, strength_k)) * clamp01((near1 - dist) * inv_span);
        if (table_on) strength *= 1.0f - by_table(h, table, from_eye);
        if (depth_on) strength *= 1.0f - by_depth(h, from_eye);
        if (drop_unseen && !(keep_age > age) && !(keep_far > dist)) {
            const F4 d = _mm_add_ps(_mm_mul_ps(pz, Z(pos)), _mm_add_ps(_mm_mul_ps(py, Y(pos)), _mm_mul_ps(px, X(pos))));
            if (strength < F32(0x3B808080) || _mm_movemask_ps(_mm_cmplt_ps(_mm_add_ps(_mm_sub_ps(d, pw), S(radius)), _mm_setzero_ps()))) continue;
        }
        box_lo = _mm_min_ps(box_lo, _mm_sub_ps(pos, S(radius)));     /* the first one replaces the marker (no number) */
        box_hi = _mm_max_ps(box_hi, _mm_add_ps(pos, S(radius)));
        uint8_t* p = parts + kept++ * PIECE;
        if (p != q) memmove(p, q, PIECE);

        const float first = RF(p + 12);
        float turn = turns * age + first;
        if (!on_and_on) {                               /* at most once round */
            const float c = F32(0x3F7FF972);
            turn = turn > first + c ? first + c : turn; turn = turn > first - c ? turn : first - c;
        }
        turn = fabsf(turn) < 1048576.0f ? turn - (float)(int32_t)turn : 0.0f;
        memcpy(v, p, 12);
        put_half3(v + 12, side, to_half(strength));
        put_half3(v + 20, _mm_mul_ps(S(size), get_half3(p + 30)), to_half(turn));
        v += SPRITE;
    }
    float f[4];
    _mm_storeu_ps(f, box_lo); for (int i = 0; i < 3; i++) WF(h + 0x1F0 + i * 4, f[i]);
    _mm_storeu_ps(f, box_hi); for (int i = 0; i < 3; i++) WF(h + 0x1FC + i * 4, f[i]);
    return kept;
}

static int run_job(wws_njob* nj)
{
    static FX_TLS J* s_j;
    J* j = s_j;
    if (!j) { j = s_j = (J*)malloc(sizeof *j); if (!j) return io_decline(nj, IO_MEM, 0, sizeof *j); }
    GUARD_ON(j, in); GUARD_ON(j, out);
    if (!nj->params || nj->params_len < 8) return io_decline(nj, IO_PARAM, 0, nj->params_len);
    const uint32_t state = R32(nj->params), to = R32(nj->params + 4);
    uint8_t* h = (uint8_t*)(((uintptr_t)j->in + 15) & ~(uintptr_t)15);
    const uint32_t have = io_gather(nj, 1, h, IN_BYTES);
    if (!have) return 0;
    if (have < HEAD || ((state | to) & 15)) return io_decline(nj, IO_SIZE, state, have);
    const uint8_t* table = h[0x7C] ? h + HEAD : NULL;
    const uint32_t emit = HEAD + (table ? LIGHT_TABLE : 0), ebytes = R32(h + 0x21C), at = emit + ebytes;
    const uint32_t old = R32(h + 0x20C), n_new = R32(h + 0x210);
    if (ebytes > have || ebytes % EMITTER || at > have) return io_decline(nj, IO_SIZE, ebytes, have);
    const uint32_t room = (IN_BYTES - at) / PIECE;
    if (old > room || n_new > room - old || at + old * PIECE > have) return io_decline(nj, IO_SIZE, old, n_new);
    if (!io_cursor(nj, R32(h + 0x128))) return io_decline(nj, IO_EA, R32(h + 0x128), 4);
    rnd_seed(&j->r, R32(h + 0x208));
    const uint32_t made = begin_new(j, h, h + emit, h + at, h + at + old * PIECE, room - old);
    if (made != n_new) return io_decline(nj, IO_SIZE, made, n_new);
    const uint32_t kept = step(h, table, h + at, old + n_new, j->out);
    W32(h + 0x20C, kept); W32(h + 0x210, 0); W32(h + 0x214, kept); W32(h + 0x21C, 0);
    const uint32_t size = kept * SPRITE, ea = take(nj, R32(h + 0x128), R32(h + 0x12C), (size + 15) & ~15u);
    W32(h + 0x218, ea);
    nj->put(nj, state, h + 0x1F0, 48, NULL);
    put_open(nj, to, h + at, kept * PIECE);
    if (ea) put_open(nj, ea, j->out, size);
    return 1;
}
static int run207(wws_njob* nj) { return run_spu_floats(nj, run_job); }

#ifdef J7_V3
const wws_nmod wws_nmod_207_v3 = { 207, "streaks", run207, NULL, s_reasons, 0x2u, 0 };
#else
const wws_nmod wws_nmod_207 = { 207, "streaks", run207, NULL, s_reasons, 0x2u, 0 };
#endif

#pragma clang attribute pop
