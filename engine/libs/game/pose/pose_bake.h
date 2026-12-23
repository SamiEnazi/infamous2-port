/* pose_bake.h -- clips unpacked once (part of pose_eval.c).
 *
 * The game keeps a clip in frame sets of up to 128 frames: a bit per track and frame says where a key is, the keys are packed in
 * 15 to 48 bits. Finding the two keys around a time and unpacking them for every track is what a sample costs. Here a set in use
 * is unpacked on a pool thread into a row a frame, all joints in the rig's order, four side by side: a sample is two rows mixed.
 * Until it is ready (the first poses of a clip nobody played lately) the packed data is sampled as job 218 does it.
 *   turns: 16 bits a number (0.003 degrees), every joint in every row, the neighbours' signs made equal: mixing needs no test
 *   places, scales: floats, only for the fours where one moves; channels: floats
 * Rows 0 .. n + 1 of a set of n frames (n + 1 = the next set's first). Room: about 1.6 KB a row for a person: a hundred clips of
 * two seconds are 10 MB. The oldest go when the room is full (between frames, when no pose is being made). */
#ifndef POSE_BAKE_H
#define POSE_BAKE_H

typedef struct pp_bake {
    uint32_t clip, set, perm, mirror;             /* the key */
    uint32_t hsign, csign, hs, cs, cea, first, n, G, NU, bytes;
    volatile uint32_t used;                       /* the frame it was last read in */
    int full, ones;                               /* it speaks for every joint and channel; every scale is 1 */
    uint32_t nt, ns, ut, us;                      /* fours whose places / scales move, 4-lane units a row */
    int16_t* q;                                   /* [row][G][16]: x4 y4 z4 w4 */
    float (*t0)[12], (*s0)[12];                   /* [G]: the places / scales that do not move */
    uint16_t *tg, *sg; float (*t)[12], (*s)[12];  /* the ones that do: which four, [row][nt] */
    float *ch, *w, *cw;                           /* [row][up4(NU)]; [G][4], [up4(NU)] weights 0 .. 1 */
    uint64_t roams[PP_MAX_JOINTS / 64]; int roam; /* joints it carries away from where they rest, farther than their class allows: no level of detail leaves them out */
    float* move;                                  /* [row]: how far (cm) its joints are from the clip's first frame at most */
    void* block;
} pp_bake;

#define BAKE_SLOTS 8192u                          /* a power of two */
#define BAKE_ASKS 256u
static pp_bake* volatile s_bake[BAKE_SLOTS];
typedef struct { uint32_t clip, set, mirror, perm; pp_rig* rig; } bake_ask;
static bake_ask s_ask[BAKE_ASKS]; static volatile uint32_t s_ask_in, s_ask_out, s_ask_lock;
static volatile uint32_t s_frame;                 /* pose frames so far (quiet) */
static uint64_t s_bake_bytes;
static pp_bake* s_old[BAKE_SLOTS]; static uint32_t s_nold;         /* replaced: freed in quiet() */

static void lock_take(volatile uint32_t* l) { while (__atomic_exchange_n(l, 1u, __ATOMIC_ACQUIRE)) _mm_pause(); }
static void lock_give(volatile uint32_t* l) { __atomic_store_n(l, 0u, __ATOMIC_RELEASE); }
static uint32_t bake_hash(uint32_t clip, uint32_t set, uint32_t perm, uint32_t mirror) { return mix32(mix32(clip * 0x9E3779B1u, set * 2 + mirror), perm); }

/* a clip's header as the samplers need it, and the set that holds a time */
typedef struct { const uint8_t *H, *C; uint32_t ea, hs, cs, cea, set, sets, first, n, ws, cJ, cU, f; float frac; } clip_at;
static const uint8_t s_no_set[64];
static uint32_t set_sign(const uint8_t* C, uint32_t cs)
{
    uint32_t v[8]; if (cs < 32) return 1;
    memcpy(v, C, 16); memcpy(v + 4, C + cs - 16, 16);
    uint32_t h = cs, m; for (int i = 0; i < 8; i++) h = mix32(h, v[i]);
    memcpy(&m, C + ((cs / 3) & ~3u), 4); h = mix32(h, m); memcpy(&m, C + ((cs / 2) & ~3u), 4); h = mix32(h, m);
    return h;
}
static int clip_set(const pp_io* io, clip_at* k, uint32_t set)
{
    const uint8_t* H = k->H; const uint32_t od = 0x38 + RW(H + 0x38), oi = 0x3C + RW(H + 0x3C);
    k->set = set; k->first = RU(H + oi + 4 * set); k->n = RU(H + oi + 4 * set + 2);
    k->cs = RW(H + od + 8 * set) & 0x7FFF; k->cea = k->ea + RW(H + od + 8 * set + 4);
    if (k->n > 128 || (k->cs && k->cs < 16)) return 0;
    if (!k->cs) { k->C = s_no_set; k->cs = sizeof s_no_set; k->cea = 0; return 1; }     /* a still clip has no frame sets */
    return (k->C = io->read(io->me, k->cea, k->cs)) != NULL;
}
static int clip_open(const pp_io* io, uint32_t ea, float time, const pp_rig* r, clip_at* k)
{
    if (ea & 15) return 0;
    const uint8_t* H = io->read(io->me, ea, 0x60);
    if (!H || RW(H) != 0x45413035) return 0;                         /* "EA05" */
    k->ea = ea; k->hs = RU(H + 0xC); k->H = H;
    if (k->hs < 0x60 || !io->read(io->me, ea, k->hs)) return 0;
    const uint32_t hs = k->hs, od = 0x38 + RW(H + 0x38), oi = 0x3C + RW(H + 0x3C);
    k->cJ = RU(H + 0xE); k->sets = RU(H + 0x12); k->cU = RW(H + 0x30); k->ws = RW(H + 0x28);
    if (k->ws > 0x10000 || k->cJ > r->N || k->cU > r->NU || !k->sets || od > hs || oi > hs || od + 8 * k->sets > hs || oi + 4 * k->sets > hs) return 0;
    float t = time * RF(H + 8);
    t = t > 0 ? (t < 65535.0f ? t : 65535.0f) : 0;                   /* (NaN: 0) */
    const uint32_t frame = (uint32_t)(int32_t)t;
    uint32_t lo = 0, hi = k->sets - 1;                               /* (the last entry only says where the clip ends) */
    while (hi > lo + 1) { const uint32_t mid = (lo + hi) >> 1; if (RU(H + oi + 4 * mid) > frame) hi = mid; else lo = mid; }
    if (!clip_set(io, k, lo)) return 0;
    t -= (float)(int32_t)k->first;
    k->f = t > 0 ? (uint32_t)(int32_t)t : 0; k->frac = t - (float)(int32_t)k->f;
    if (!(k->frac >= 0)) k->frac = 0;
    if (k->f > k->n) { k->f = k->n; k->frac = 1.0f; }
    return 1;
}
/* its weights: a byte a joint (up to 4), a byte a channel, into jw (N) and cw (NU) by joint. 1 = all of them 255 */
static int clip_weights(const pp_io* io, const clip_at* k, const pp_rig* r, uint8_t* jw, uint8_t* cw)
{
    const uint32_t N = r->N, NU = r->NU, c4 = (k->cJ + 3) & ~3u;
    const uint8_t* wb = k->ws ? io->read(io->me, k->ea + RW(k->H + 0x34), k->ws) : NULL;
    memset(jw, 0, N + 4); memset(cw, 0, NU + 4);
    if (!k->ws) { memset(jw, 255, k->cJ); memset(cw, 255, k->cU); }
    else if (wb) {
        memcpy(jw, wb, k->ws < k->cJ ? k->ws : k->cJ);
        if (k->ws > c4) memcpy(cw, wb + c4, k->ws - c4 < k->cU ? k->ws - c4 : k->cU);
    }
    return !k->ws && k->cJ == N && k->cU == NU;
}

/* working room of a bake, a thread's: rows of floats before they are packed */
static PP_TLS room t_bake, t_aos;
/* a pose by joint, as job218's sampler and touches want it */
static int aos_pose(const pp_rig* r, pose* o)
{
    const uint32_t nj = (r->N + 8) & ~3u, nu = (r->NU + 8) & ~3u;
    uint8_t* p = room_for(&t_aos, sizeof(jnt) * nj + 4 * nu + nj + nu + 16);
    if (!p) return 0;
    o->j = (jnt*)p; o->ch = (float*)(p + sizeof(jnt) * nj); o->jw = (uint8_t*)(o->ch + nu); o->cw = o->jw + nj; o->nj = r->N; o->nch = r->NU; o->full = 0;
    return 1;
}
static int sample_aos(const pp_rig* r, const clip_at* k, uint32_t f, float frac, pose* o)
{
    memcpy(o->j, r->rest, sizeof(jnt) * 4 * r->G); memset(o->ch, 0, 4 * ((r->NU + 4) & ~3u));
    return sample(o, k->H, k->hs, k->C, k->cs, k->n, f, frac);
}

static pp_bake* bake_find(uint32_t clip, uint32_t set, uint32_t perm, uint32_t mirror, const clip_at* k)
{
    const uint32_t h = bake_hash(clip, set, perm, mirror);
    for (uint32_t i = 0; i < 16; i++) {
        pp_bake* b = __atomic_load_n(&s_bake[(h + i) & (BAKE_SLOTS - 1)], __ATOMIC_ACQUIRE);
        if (!b || b->clip != clip || b->set != set || b->perm != perm || b->mirror != mirror) continue;
        if (b->hs != k->hs || b->cs != k->cs || b->cea != k->cea || b->n != k->n || b->first != k->first || b->hsign != set_sign(k->H, 0x60) || b->csign != set_sign(k->C, k->cs)) {
            PP_COUNT(stale, 1);                    /* another clip lies there now: it is unpacked anew */
            return NULL;
        }
        if (b->used != s_frame) b->used = s_frame;
        return b;
    }
    return NULL;
}
static void bake_want(pp_rig* r, uint32_t clip, uint32_t set, uint32_t mirror)
{
    lock_take(&s_ask_lock);
    const uint32_t in = s_ask_in, out = s_ask_out; int there = in - out >= BAKE_ASKS;      /* full: a later pose asks again */
    for (uint32_t i = out; !there && i != in; i++) { const bake_ask* a = &s_ask[i % BAKE_ASKS]; there = a->clip == clip && a->set == set && a->mirror == mirror && a->perm == r->perm; }
    if (!there) { s_ask[in % BAKE_ASKS] = (bake_ask){ clip, set, mirror, r->perm, r }; __atomic_store_n(&s_ask_in, in + 1, __ATOMIC_RELEASE); PP_COUNT(asks, 1); }
    lock_give(&s_ask_lock);
}
static void mirror_bytes(const pp_rig* r, uint8_t* w)
{
    for (uint32_t k = 0; k < r->nmirror; k++) {
        const uint32_t a = RU(r->mirror_ + 8 * k), b = RU(r->mirror_ + 8 * k + 2);
        if (a < r->N && b < r->N) { const uint8_t x = w[a]; w[a] = w[b]; w[b] = x; }
    }
}
static void bake_free(pp_bake* b) { if (b) { pp_free(b->block); pp_free(b); } }

static pp_bake* bake_make(const pp_io* io, const bake_ask* a)
{
    pp_rig* const r = a->rig; clip_at k; pose o; const uint32_t G = r->G, NU4 = (r->NU + 3) & ~3u;
    if (!clip_open(io, a->clip, 0, r, &k) || a->set >= k.sets || !clip_set(io, &k, a->set) || !aos_pose(r, &o)) return NULL;
    const uint32_t rows = k.C == s_no_set ? 2 : k.n + 2, hsign = set_sign(k.H, 0x60), csign = set_sign(k.C, k.cs);
    float* tmp = (float*)room_for(&t_bake, sizeof(float) * (rows + 1) * G * 40 + 64);
    pp_bake* b = pp_alloc(sizeof *b);
    if (!tmp || !b) { pp_free(b); return NULL; }
    memset(b, 0, sizeof *b);
    float (*Q)[16] = (float (*)[16])tmp, (*T)[12] = (float (*)[12])(tmp + 16 * (rows + 1) * G), (*S)[12] = T + (rows + 1) * G;
    float* chs = pp_alloc(4 * (rows * NU4 + 16));
    if (!chs) { pp_free(b); return NULL; }
    uint8_t jw[PP_MAX_JOINTS + 8], cw[1024 + 8];
    b->full = clip_weights(io, &k, r, jw, cw);
    /* the clip's first frame, for `move`: row `rows` */
    int have0 = a->set == 0, ok = 1;
    for (uint32_t row = 0; ok && row <= rows; row++) {
        clip_at z = k;
        if (row == rows) { if (have0) break; if (!clip_set(io, &z, 0) || !sample_aos(r, &z, 0, 0, &o)) break; have0 = 2; }
        else ok = sample_aos(r, &k, row <= k.n ? row : k.n, row <= k.n ? 0.0f : 1.0f, &o);
        if (!ok) break;
        if (a->mirror && r->nmirror) { memcpy(o.jw, jw, r->N); mirror(&o, r->mirror_, r->nmirror); }
        for (uint32_t g = 0; g < G; g++) for (uint32_t i = 0; i < 4; i++) {
            const uint32_t s = 4 * g + i, j = r->joint[s]; const jnt* J = j != 0xFFFF ? &o.j[j] : &s_idj; float v[4];
            v4 q = J->q;
            if (bad3(q) || !(dot4(q, q) > 1e-12f)) q = IDQ;
            q = norm4(q);
            float (*prev)[16] = Q + (row == rows ? 0 : row ? (row - 1) * G : 0) + g;
            _mm_storeu_ps(v, q);
            float d = row ? prev[0][i] * v[0] + prev[0][4 + i] * v[1] + prev[0][8 + i] * v[2] + prev[0][12 + i] * v[3] : 1;
            const float sg = d < 0 ? -1.0f : 1.0f;
            for (int c = 0; c < 4; c++) Q[row * G + g][4 * c + i] = v[c] * sg;
            _mm_storeu_ps(v, bad3(J->t) ? _mm_setzero_ps() : J->t); for (int c = 0; c < 3; c++) T[row * G + g][4 * c + i] = v[c];
            _mm_storeu_ps(v, bad3(J->s) ? F1(1) : J->s); for (int c = 0; c < 3; c++) S[row * G + g][4 * c + i] = v[c];
        }
        if (row < rows) for (uint32_t c = 0; c < NU4; c++) { const float x = c < r->NU ? o.ch[c] : 0; chs[row * NU4 + c] = x == x ? x : 0; }
    }
    if (!ok) { pp_free(chs); pp_free(b); return NULL; }
    /* what moves */
    uint16_t tg[PP_MAX_JOINTS / 4 + 2], sg_[PP_MAX_JOINTS / 4 + 2]; uint32_t nt = 0, ns = 0; b->ones = 1;
    for (uint32_t g = 0; g < G; g++) {
        int mt = 0, ms = 0;
        for (uint32_t row = 0; row < rows; row++) for (int c = 0; c < 12; c++) {
            mt |= absf(T[row * G + g][c] - T[g][c]) > 2e-4f; ms |= absf(S[row * G + g][c] - S[g][c]) > 1e-5f;
            if (absf(S[row * G + g][c] - 1.0f) > 1e-5f) b->ones = 0;
        }
        if (mt) tg[nt++] = (uint16_t)g;
        if (ms) sg_[ns++] = (uint16_t)g;
    }
    const size_t bytes = (size_t)rows * G * 32 + 2 * (size_t)G * 48 + (size_t)rows * (nt + ns) * 48 + 4 * (size_t)rows * NU4 + 16 * (size_t)G + 4 * (size_t)NU4 + 2 * (size_t)(nt + ns) + 4 * (size_t)rows + 256;
    uint8_t* m = b->block = pp_alloc(bytes);
    if (!m) { pp_free(chs); pp_free(b); return NULL; }
#define PART(n) (m += ((n) + 15) & ~(size_t)15, m - (((n) + 15) & ~(size_t)15))
    b->q = (int16_t*)PART((size_t)rows * G * 32); b->t0 = (void*)PART((size_t)G * 48); b->s0 = (void*)PART((size_t)G * 48);
    b->t = (void*)PART((size_t)rows * nt * 48); b->s = (void*)PART((size_t)rows * ns * 48);
    b->ch = (float*)PART(4 * (size_t)rows * NU4); b->w = (float*)PART(16 * (size_t)G); b->cw = (float*)PART(4 * (size_t)NU4);
    b->move = (float*)PART(4 * (size_t)rows); b->tg = (uint16_t*)PART(2 * (size_t)nt); b->sg = (uint16_t*)PART(2 * (size_t)ns);
#undef PART
    for (size_t i = 0; i < (size_t)rows * G * 16; i++) b->q[i] = (int16_t)_mm_cvtss_si32(_mm_set_ss(((const float*)Q)[i] * 32767.0f));
    memcpy(b->t0, T, 48 * (size_t)G); memcpy(b->s0, S, 48 * (size_t)G); memcpy(b->ch, chs, 4 * (size_t)rows * NU4);
    for (uint32_t row = 0; row < rows; row++) {
        for (uint32_t i = 0; i < nt; i++) memcpy(b->t[row * nt + i], T[row * G + tg[i]], 48);
        for (uint32_t i = 0; i < ns; i++) memcpy(b->s[row * ns + i], S[row * G + sg_[i]], 48);
    }
    memcpy(b->tg, tg, 2 * nt); memcpy(b->sg, sg_, 2 * ns);
    if (a->mirror && r->nmirror) mirror_bytes(r, jw);
    for (uint32_t s = 0; s < 4 * G; s++) b->w[s] = r->joint[s] == 0xFFFF ? 1.0f : jw[r->joint[s]] * (1.0f / 255.0f);
    for (uint32_t c = 0; c < NU4; c++) b->cw[c] = c < r->NU ? cw[c] * (1.0f / 255.0f) : 0;
    /* how far each row is from the clip's first frame: a turned joint moves what hangs on it by its reach times the chord */
    const float (*Z)[16] = (const float (*)[16])(have0 == 1 ? Q : Q + rows * G), (*Zt)[12] = (const float (*)[12])(have0 == 1 ? T : T + rows * G);
    for (uint32_t row = 0; row < rows; row++) {
        float most = have0 ? 0 : 1e9f;
        for (uint32_t s = 0; have0 && s < 4 * G; s++) {
            const uint32_t g = s / 4, i = s & 3, j = r->joint[s];
            if (j == 0xFFFF || b->w[s] == 0) continue;
            const float *x = Q[row * G + g], *y = Z[g], *u = T[row * G + g], *v = Zt[g], d = x[i] * y[i] + x[4 + i] * y[4 + i] + x[8 + i] * y[8 + i] + x[12 + i] * y[12 + i];
            const float a_ = u[i] - v[i], b_ = u[4 + i] - v[4 + i], c_ = u[8 + i] - v[8 + i];
            float reach = 4.0f + (r->reach[j] < 150.0f ? r->reach[j] : 150.0f);
            const float w = reach * 2.0f * sqrf(1.0f - d * d) + sqrf(a_ * a_ + b_ * b_ + c_ * c_);
            if (w > most) most = w;
        }
        b->move[row] = most;
    }
    /* the joints it carries off (a hand's target, a thing held) */
    for (uint32_t s = 0; s < 4 * G; s++) {
        const uint32_t j = r->joint[s], g = s / 4, i = s & 3;
        if (j == 0xFFFF || !r->cls[j]) continue;
        float at[3], d = 0; for (int c = 0; c < 3; c++) at[c] = ((const float*)&r->rest[j].t)[c];
        for (uint32_t row = 0; row < rows; row++) { const float* u = T[row * G + g]; const float x = u[i] - at[0], y = u[4 + i] - at[1], z = u[8 + i] - at[2], e = x * x + y * y + z * z; if (e > d) d = e; }
        const float most = r->cls[j] < PP_CLASSES - 1 ? s_class_reach[r->cls[j]] * 0.7f : 3.0f;
        if (d > most * most) { NEED(b->roams, j); b->roam = 1; }
    }
    pp_free(chs);
    /* the memory may have changed under the work (a clip that left): then it is not kept */
    clip_at again;
    if (!clip_open(io, a->clip, 0, r, &again) || a->set >= again.sets || !clip_set(io, &again, a->set) || set_sign(again.H, 0x60) != hsign || again.cs != k.cs || again.cea != k.cea || set_sign(again.C, again.cs) != csign) { bake_free(b); return NULL; }
    b->clip = a->clip; b->set = a->set; b->perm = r->perm; b->mirror = a->mirror; b->hsign = hsign; b->csign = csign; b->hs = k.hs; b->cs = k.cs; b->cea = k.cea;
    b->first = k.first; b->n = k.n; b->G = G; b->NU = NU4; b->nt = nt; b->ns = ns; b->bytes = (uint32_t)(bytes + sizeof *b); b->used = s_frame;
    return b;
}
static void bake_put(pp_bake* b)
{
    const uint32_t h = bake_hash(b->clip, b->set, b->perm, b->mirror); uint32_t best = 0, age = 0; int found = 0;
    lock_take(&s_ask_lock);
    for (uint32_t i = 0; i < 16; i++) {                              /* its old one's place, else a free one, else the oldest's */
        const uint32_t at = (h + i) & (BAKE_SLOTS - 1); const pp_bake* o = s_bake[at];
        if (o && o->clip == b->clip && o->set == b->set && o->perm == b->perm && o->mirror == b->mirror) { best = at; break; }
        const uint32_t v = o ? s_frame - o->used : ~0u;
        if (!found || v > age) { best = at; age = v; found = 1; }
    }
    pp_bake* o = s_bake[best];
    if (o && s_nold == BAKE_SLOTS) { lock_give(&s_ask_lock); bake_free(b); return; }
    if (o) { s_old[s_nold++] = o; s_bake_bytes -= o->bytes; }
    s_bake_bytes += b->bytes;
    __atomic_store_n(&s_bake[best], b, __ATOMIC_RELEASE);
    lock_give(&s_ask_lock);
}
static int bake_one(const pp_io* io)
{
    if (__atomic_load_n(&s_ask_in, __ATOMIC_ACQUIRE) == __atomic_load_n(&s_ask_out, __ATOMIC_ACQUIRE)) return 0;
    lock_take(&s_ask_lock);
    if (s_ask_in == s_ask_out) { lock_give(&s_ask_lock); return 0; }
    const bake_ask a = s_ask[s_ask_out % BAKE_ASKS]; s_ask_out++;
    lock_give(&s_ask_lock);
    const unsigned csr = _mm_getcsr(); _mm_setcsr(PP_CSR);
    pp_bake* b = bake_make(io, &a);
    _mm_setcsr(csr);
    if (b) { PP_COUNT(bakes, 1); PP_COUNT(bake_bytes, b->bytes); bake_put(b); }
    return 1;
}
#endif
