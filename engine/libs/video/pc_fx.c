/* pc_fx.c -- the particle emitters on the GPU: the slots, and one packet a frame (pc/fx, track E1a; pc_fx.h).
 *
 * A slot is an emitter's particles: 512 places in the GPU's state buffer. This side knows only which places are taken and
 * until when (a particle's life is known at its birth), the emitter's last parameters, and what the GPU measured some
 * frames ago (box, distances). Nothing here walks over particles.
 *
 * Packets go round a ring. One is always open: the main thread collects parameters and births in it, pc_fx_publish hands it
 * over and opens the next. No free one (the draw thread is far behind): it stays open and goes on collecting; births have
 * their own birth times, so nothing is lost by that. Everything is allocated in pc_fx_start, before play.
 *
 * Numbers: whatever goes into a packet is finite and bounded (clean4), whatever comes back is looked at before it is used.
 * PS3_PC_FXGPU_CHECK=1 looks once more at every finished packet and counts what is not. */
#include "pc_fx.h"
#include "../game/pc_hits.h"
#include "pc_fx_build.h"
#include "../../include/ps3emu/ps3_settings.h"

#include <math.h>
#include <smmintrin.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t u32;
#define RING      6u                             /* packets */
#define ORDERS    8u                             /* frames whose cuts job 203 can still ask for */
#define BORN      4u                             /* births' boxes that no measurement covers yet */
#define COLL_MAX  32u
#define PIC_WORDS (0x2400u / 4u)
#define BOUND     1e12f                          /* no parameter is larger: squares stay far inside a float */
#define NEAR_CM   800.0f                         /* an emitter this near is always drawn: it may surround the eye */

typedef struct { u32 serial; float lo[3], hi[3]; } born_box;
typedef struct {
    u32      used, gen;
    u32      mask[16];
    int32_t  death[FXG_SLOT];
    u32      high, live;                         /* places in use, particles alive */
    int32_t  last;                               /* the tick its particles stand at (the last packet it was in) */
    int      ran;                                /* it has been in a packet */
    int32_t  now;                                /* the tick mask[] is right for */
    fxg_em   em;                                 /* a, b, c are filled in at the packet's end */
    float    rows[3][4];                         /* its space -> the world, not moved to org */
    double   org[3];
    int      has_org, has_em;
    u32      shape, ncol;
    u32      births, births_at, packet;          /* new ones in the open packet; the packet it has something new in */
    born_box born[BORN]; u32 n_born;             /* absolute, its own space */
    float    lo[3], hi[3];                       /* what the GPU measured (absolute), if has_box */
    int      has_box;
    float    d_near, d_far, d_mid; int has_d;    /* distances then; d_mid: to the box's centre, then */
    float    own;                                /* its particles' own size, a running mean */
    float    reach;                              /* the largest speed of its births, cm/s */
    int      visible;
    u32      grid; int32_t grid_at;              /* its distance lines are GRID << grid cm apart; when it last needed that */
} fx_slot;

static struct {
    int           started, ok;
    pc_fx_packet* pk;                            /* RING */
    fx_slot*      slot;                          /* PC_FX_SLOTS */
    float       (*coll)[COLL_MAX * FXG_COLL_WORDS];
    u32           free_n; uint16_t free[PC_FX_SLOTS];
    u32           open, n_used;                  /* the open packet's serial */
    int           view;                          /* the open packet has a view */
    int32_t       now;
    int           check, list_bad;
    struct { u32 serial; float mid[PC_FX_SLOTS]; } *hist;      /* ORDERS: distance to each slot's centre, for its results */
    pc_fx_stats   st;
} M;
static struct { float at[FXG_MAX_PER][4]; u32 per; } s_corner[2];              /* the main thread's, as M; per 0 = not known */
/* between the threads */
static u32 s_pub, s_done, s_ran;                 /* the last serial handed over, given back, run */
static int s_gpu_ready, s_lists_bad;
typedef struct { u32 serial; uint8_t in[PC_FX_SLOTS]; float edge[PC_FX_SLOTS][FXG_EDGES], nearest[PC_FX_SLOTS]; } fx_order;
static fx_order* s_order;                        /* ORDERS */
/* the measurements: one writer (the draw thread), one reader (main) */
#define RES 8u
typedef struct { u32 n; u32 rb[PC_FX_SLOTS * FXG_RB_WORDS]; } fx_res;
static fx_res* s_res;
static u32 s_res_w, s_res_r;
static uint64_t s_stale, s_res_lost, s_note[PC_FX_NOTES];

#define LOAD(p) __atomic_load_n(p, __ATOMIC_ACQUIRE)
#define STORE(p, v) __atomic_store_n(p, v, __ATOMIC_RELEASE)
#define ADD(p, v) __atomic_fetch_add(p, v, __ATOMIC_RELAXED)

static inline u32 bits(float f) { u32 v; memcpy(&v, &f, 4); return v; }
static inline float flt(u32 v) { float f; memcpy(&f, &v, 4); return f; }
static inline int fin(float f) { return (bits(f) & 0x7F800000u) != 0x7F800000u; }
/* n x 4 floats: a NaN becomes 0, the rest stays within BOUND. How many fours were touched */
static u32 clean4(float* f, u32 n)
{
    const __m128 hi = _mm_set1_ps(BOUND), lo = _mm_set1_ps(-BOUND);
    u32 bad = 0;
    for (u32 k = 0; k < n; k++) {
        const __m128 v = _mm_loadu_ps(f + 4 * k);
        const __m128 w = _mm_min_ps(_mm_max_ps(_mm_and_ps(v, _mm_cmpord_ps(v, v)), lo), hi);
        if (_mm_movemask_ps(_mm_cmpneq_ps(v, w))) { _mm_storeu_ps(f + 4 * k, w); bad++; }
    }
    return bad;
}

/* ---- the start ------------------------------------------------------------------------------------------------------------ */
/* (more particles) PS3_PC_FX_MORE = 1 (the game's number), 1.5, 2, 3, 5 or 8 times the sparks; PS3_PC_FX_MORE_SMOKE = 1: smoke, dust and
 * debris too. Live (F2, Effects). An emitter with extra ones never has more than FX_MORE_MAX: the game counts the living and
 * bears no more than 451 less those, so its own always find room. */
#define FX_MORE_MAX 400u
static volatile int s_more_q, s_more_smoke;                          /* extra ones a particle, in quarters */
static int more_apply(const char* v)
{
    double f = v && *v ? atof(v) : 1.0;
    if (!(f >= 1.0)) f = 1.0;
    if (f > 8.0) f = 8.0;
    s_more_q = (int)((f - 1.0) * 4.0 + 0.5);
    return 1;
}
/* PS3_PC_FX_MORE_LIGHT = auto (the more there are, the less each gives) or a percentage; PS3_PC_FX_MORE_LIFE = 1 .. 3 */
static volatile int s_more_light = -1, s_more_life = 100;            /* per cent; -1 = auto */
static int more_light_apply(const char* v)
{
    const int p = v && *v >= '0' && *v <= '9' ? atoi(v) : -1;
    s_more_light = p > 100 ? 100 : p;
    return 1;
}
static int more_life_apply(const char* v)
{
    double f = v && *v ? atof(v) : 1.0;
    if (!(f >= 1.0)) f = 1.0;
    if (f > 3.0) f = 3.0;
    s_more_life = (int)(f * 100.0 + 0.5);
    return 1;
}
static float more_dim(float more)
{
    const int p = s_more_light;
    if (p >= 0) return 1.0f - 0.01f * (float)p;
    return more > 0.0f ? 1.0f - (powf(1.0f + more, 0.65f) - 1.0f) / more : 0.0f;   /* x2 0.57 each, x3 0.52, x8 0.41 */
}
static volatile int s_smoke_real;                                    /* PS3_PC_FX_SMOKE_REAL = 1: FXG_SMOKE */
static int smoke_real_apply(const char* v) { s_smoke_real = v && *v == '1'; return 1; }
static volatile int s_hit;                                           /* PS3_PC_FX_HIT = 1: FXG_HIT */
pc_fx_scene g_pc_fx_scene;
int pc_fx_hit_on(void) { return s_hit; }
static volatile int s_fluid;                                         /* PS3_PC_FX_FLUID = 1: FXG_FLUID; only FXG_SMOKE stirs the air */
int pc_fx_fluid_on(void) { return s_fluid && s_smoke_real; }
static int fluid_apply(const char* v) { s_fluid = v && *v == '1'; return 1; }
static volatile int s_impact, s_wake, s_wanted;                      /* PS3_PC_FX_IMPACT, PS3_PC_FX_WAKE (pc_hits.h) */
int pc_fx_impact_on(void) { return s_impact; }
int pc_fx_wake_on(void) { return s_wake; }
int pc_fx_movers_on(void) { return s_wake || pc_fx_fluid_on(); }
int pc_hits_wanted(void)
{
    static int start = -1;
    if (start < 0) { const char *a = getenv("PS3_PC_FX_IMPACT"), *b = getenv("PS3_PC_FX_WAKE"), *c = getenv("PS3_PC_FX_FLUID"); start = (a && *a == '1') || (b && *b == '1') || (c && *c == '1'); }
    return start || s_impact || s_wake || s_fluid;
}
int32_t pc_fx_now(void) { return LOAD(&M.now); }
static int impact_apply(const char* v) { s_impact = v && *v == '1'; return 1; }
static int wake_apply(const char* v) { s_wake = v && *v == '1'; return 1; }
static int hit_apply(const char* v) { s_hit = v && *v == '1'; return 1; }
static int more_smoke_apply(const char* v) { s_more_smoke = v && *v == '1'; return 1; }

int pc_fx_start(void)
{
    if (M.started) return M.ok;
    M.started = 1;
    const char* c = getenv("PS3_PC_FXGPU_CHECK");
    M.check = c && *c && *c != '0';
    M.pk = (pc_fx_packet*)calloc(RING, sizeof *M.pk);
    M.slot = (fx_slot*)calloc(PC_FX_SLOTS, sizeof *M.slot);
    M.coll = calloc(PC_FX_SLOTS, sizeof *M.coll);
    M.hist = calloc(ORDERS, sizeof *M.hist);
    s_order = (fx_order*)calloc(ORDERS, sizeof *s_order);
    s_res = (fx_res*)calloc(RES, sizeof *s_res);
    int ok = M.pk && M.slot && M.coll && M.hist && s_order && s_res;
    for (u32 k = 0; ok && k < RING; k++) {
        if (!(M.pk[k].data = (u32*)malloc(PC_FX_WORDS * 4u))) ok = 0;
        else { memset(M.pk[k].data, 0, PC_FX_WORDS * 4u); M.pk[k].cap_words = PC_FX_WORDS; }     /* (touched now, not in play) */
    }
    if (!ok) { fprintf(stderr, "[fxgpu] no memory for the emitters: they stay on the CPU\n"); return 0; }
    for (u32 k = 0; k < PC_FX_SLOTS; k++) M.free[k] = (uint16_t)(PC_FX_SLOTS - 1u - k);
    M.free_n = PC_FX_SLOTS;
    M.open = 1; M.pk[1u % RING].serial = 1; M.pk[1u % RING].n_words = PIC_WORDS;
    more_apply(getenv("PS3_PC_FX_MORE")); more_smoke_apply(getenv("PS3_PC_FX_MORE_SMOKE"));
    ps3_setting_register("PS3_PC_FX_MORE", more_apply); ps3_setting_register("PS3_PC_FX_MORE_SMOKE", more_smoke_apply);
    more_light_apply(getenv("PS3_PC_FX_MORE_LIGHT")); more_life_apply(getenv("PS3_PC_FX_MORE_LIFE"));
    impact_apply(getenv("PS3_PC_FX_IMPACT")); ps3_setting_register("PS3_PC_FX_IMPACT", impact_apply);
    wake_apply(getenv("PS3_PC_FX_WAKE")); ps3_setting_register("PS3_PC_FX_WAKE", wake_apply);
    fluid_apply(getenv("PS3_PC_FX_FLUID")); ps3_setting_register("PS3_PC_FX_FLUID", fluid_apply);
    hit_apply(getenv("PS3_PC_FX_HIT")); ps3_setting_register("PS3_PC_FX_HIT", hit_apply);
    smoke_real_apply(getenv("PS3_PC_FX_SMOKE_REAL")); ps3_setting_register("PS3_PC_FX_SMOKE_REAL", smoke_real_apply);
    ps3_setting_register("PS3_PC_FX_MORE_LIGHT", more_light_apply); ps3_setting_register("PS3_PC_FX_MORE_LIFE", more_life_apply);
    return M.ok = 1;
}
static inline pc_fx_packet* open_packet(void) { return &M.pk[M.open % RING]; }

int pc_fx_why(uint32_t shape)
{
    if (!M.ok) return PC_FX_NO_MEMORY;
    if (!LOAD(&s_gpu_ready)) return PC_FX_NO_PASS;
    if (shape > 1u || !s_corner[shape].per) return PC_FX_NO_CORNERS;
    if (!M.view) return PC_FX_NO_VIEW;
    return LOAD(&s_lists_bad) > 0 ? PC_FX_NO_LISTS : PC_FX_YES;
}
uint32_t pc_fx_room(void)
{
    if (!M.ok) return 0;
    const u32 at = open_packet()->n_words + PC_FX_SLOTS;
    return at < open_packet()->cap_words ? (open_packet()->cap_words - at) / FXG_BIRTH_WORDS : 0u;
}
uint32_t pc_fx_slots_free(void) { return M.ok ? M.free_n : 0u; }
int pc_fx_corners(uint32_t shape, const float* corner, uint32_t per)
{
    if (shape > 1u || !per || (per & 3u) || per > FXG_MAX_PER) return 0;
    int differ = 0;
    for (u32 k = 0; k < 4u * per; k++) {
        if (!fin(corner[k]) || fabsf(corner[k]) > 1e4f) return 0;
        differ |= corner[k] != corner[k & 3u];
    }
    if (!differ) return 0;                                           /* all in one point (zeros): not written yet */
    memset(&s_corner[shape], 0, sizeof s_corner[shape]);
    memcpy(s_corner[shape].at, corner, (size_t)per * 16u);
    s_corner[shape].per = per;
    return 1;
}
void pc_fx_note(int what) { if ((u32)what < PC_FX_NOTES) ADD(&s_note[what], 1); }

/* ---- the slots ------------------------------------------------------------------------------------------------------------ */
int pc_fx_slot_new(void)
{
    if (!M.ok || !M.free_n) { M.st.crowded++; return -1; }
    const u32 i = M.free[--M.free_n];
    fx_slot* s = &M.slot[i];
    const u32 gen = (s->gen + 1u) & 0xFFFFu;
    memset(s, 0, sizeof *s);
    s->used = 1; s->gen = gen; s->now = M.now;
    M.n_used++;
    return (int)i;
}
void pc_fx_slot_free(int slot)
{
    if ((u32)slot >= PC_FX_SLOTS || !M.slot[slot].used) return;
    M.slot[slot].used = 0;
    M.free[M.free_n++] = (uint16_t)slot;
    M.n_used--;
}
uint32_t pc_fx_handle(int slot) { return PC_FX_HANDLE | (M.open & 0xFFFFu) << 10 | (u32)slot; }
const double* pc_fx_origin(int slot) { return M.slot[slot].org; }

/* the particles that are over by now leave their places */
static void expire(fx_slot* s, int32_t now)
{
    if (s->now == now && s->ran) return;
    if (now < s->now - 1440) { memset(s->mask, 0, sizeof s->mask); s->high = s->live = 0; }          /* the clock was put back */
    s->now = now;
    const __m128i t = _mm_set1_epi32(now);
    u32 live = 0, high = 0;
    for (u32 w = 0; w < 16u && 32u * w < s->high; w++) {
        u32 m = s->mask[w];
        if (!m) continue;
        u32 on = 0;
        for (u32 k = 0; k < 32u; k += 4) on |= (u32)_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(_mm_loadu_si128((const __m128i*)&s->death[32u * w + k]), t))) << k;
        s->mask[w] = m &= on;
        if (m) { live += (u32)__builtin_popcount(m); high = 32u * w + 32u - (u32)__builtin_clz(m); }
    }
    s->live = live; s->high = high;
}
static inline float hup(u32 h) { const u32 m = h & 0x7FFFu; return flt((h & 0x8000u) << 16 | (m ? (m << 13) + 0x38000000u : 0u)); }

int pc_fx_place(int slot, const float lm[3][4])
{
    fx_slot* s = &M.slot[slot];
    if (!s->used || !s->has_em) return 0;
    if (!memcmp(s->rows, lm, sizeof s->rows)) return 1;
    fxg_em e = s->em;
    if (!pc_fx_build_matrices(&e, lm, s->org)) { M.st.bad_view++; return 0; }
    M.st.cleaned += clean4(e.lm[0], 6) + clean4(e.mixb, 1);
    s->em = e;
    memcpy(s->rows, lm, sizeof s->rows);
    return 1;
}

int pc_fx_update(int slot, const pc_fx_src* in0, uint32_t shape)
{
    fx_slot* s = &M.slot[slot];
    if (!s->used || shape > 1u) return -1;
    pc_fx_src in = *in0;
    if (!s->has_org) {
        for (int k = 0; k < 3; k++) if (!(in.org[k] > -1e7 && in.org[k] < 1e7)) in.org[k] = 0;
        memcpy(s->org, in.org, sizeof s->org);
        s->has_org = 1;
    }
    memcpy(in.org, s->org, sizeof in.org);
    pc_fx_packet* p = open_packet();
    static u32 t[(FXG_SLOT + 8u) * FXG_BIRTH_WORDS];
    static float co[COLL_MAX * FXG_COLL_WORDS];
    fxg_em e;
    u32 added = 0;
    in.split = pc_fx_fluid_on() ? 3.0f : 0.0f;
    if (s_more_q > 0 || in.split > 0.0f) {
        expire(s, M.now);
        /* half of a packet stays for the game's own: with no room at all an emitter would lose those too */
        if (s->live < FX_MORE_MAX && pc_fx_room() > PC_FX_WORDS / FXG_BIRTH_WORDS / 2u) {
            in.more = 0.25f * (float)s_more_q; in.smoke = s_more_smoke; in.max_all = FX_MORE_MAX - s->live; in.added = &added;
        }
    }
    { const float m = 0.25f * (float)s_more_q; in.smoke_more = 2.0f; in.dim = more_dim(m); in.smoke_dim = more_dim(m < 2.0f ? m : 2.0f); }
    in.real = s_smoke_real; in.life = 0.01f * (float)s_more_life;   /* (the dim counts for those already in flight too) */
    const int n = pc_fx_build(&in, &e, co, t);
    if (n >= 0) M.st.births_more += added;
    if (n < 0) { M.st.declined++; return -1; }
    if (in.n_old) {                                                  /* from the CPU: all of it or nothing */
        if (s->ran || s->live || (u32)n > pc_fx_room()) { M.st.declined++; return -1; }
        s->ran = 1; s->last = in.old_at < M.now && M.now - in.old_at <= 720 ? in.old_at : M.now;   /* moved on from where they stand */
        M.st.taken++; M.st.taken_particles += in.n_old;
    }
    M.st.updates++;
    const u32 dirty = clean4(e.lm[0], offsetof(fxg_em, a) / 16u);
    u32 more = 0;
    for (u32 k = 0; k < 8; k++) for (u32 q = 0; q < 4; q += 2) {     /* (time, colour): a time that is none = the start */
        const float f = flt(e.keys[k][q]);
        if (!(f >= -BOUND && f <= BOUND)) { e.keys[k][q] = 0; more++; }
    }
    M.st.cleaned += dirty + more;
    const u32 nc = e.b[2];
    if (nc) { M.st.cleaned += clean4(co, nc * FXG_COLL_WORDS / 4u); memcpy(M.coll[slot], co, (size_t)nc * FXG_COLL_WORDS * 4u); }
    s->em = e; s->ncol = nc; s->shape = shape; s->has_em = 1;
    s->rows[0][0] = flt(0x7FC00000u);                                /* (its matrix came with S: the next pc_fx_place builds) */
    expire(s, M.now);

    /* the new ones: a place each, the lowest free */
    if (s->packet != M.open) { s->packet = M.open; s->births = 0; }
    u32 fit = (u32)n;
    if (fit > FXG_SLOT - s->live) fit = FXG_SLOT - s->live;
    const u32 had = s->births;
    if (p->n_words + (had + fit) * FXG_BIRTH_WORDS + PC_FX_SLOTS > p->cap_words) fit = 0;    /* (the packet was kept back for long) */
    M.st.births_lost += (u32)n - fit;
    if (!fit) return 0;
    u32 at = p->n_words;
    u32* w = p->data + at;
    if (had && s->births_at + had * FXG_BIRTH_WORDS == at) { at = s->births_at; w = p->data + at + had * FXG_BIRTH_WORDS; }
    else if (had) { memmove(w, p->data + s->births_at, (size_t)had * FXG_BIRTH_WORDS * 4u); w += had * FXG_BIRTH_WORDS; }
    born_box b = { M.open, { 1e30f, 1e30f, 1e30f }, { -1e30f, -1e30f, -1e30f } };
    u32 word = 0, got = 0;
    float v2 = 0, own = 0;
    for (u32 k = 0; k < fit; k++) {
        const u32* q = t + FXG_BIRTH_WORDS * k;
        const float x[3] = { flt(q[0]), flt(q[1]), flt(q[2]) }, life = hup(q[4] >> 16);
        if (!(fabsf(x[0]) < 1e7f && fabsf(x[1]) < 1e7f && fabsf(x[2]) < 1e7f)) { M.st.cleaned++; continue; }
        const int32_t death = (int32_t)q[3] + (int32_t)(life * 1440.0f + 0.5f);
        if (death <= M.now) continue;                                /* over before it was seen */
        while (s->mask[word] == 0xFFFFFFFFu) word++;                 /* (there is one: fit) */
        const u32 i = 32u * word + (u32)__builtin_ctz(~s->mask[word]);
        s->mask[word] |= 1u << (i & 31u);
        s->death[i] = death;
        if (i + 1u > s->high) s->high = i + 1u;
        memcpy(w, q, 32); w[8] = i; w += FXG_BIRTH_WORDS; got++;
        const float vx = hup(q[4]), vy = hup(q[5] >> 16), vz = hup(q[5]), vv = vx * vx + vy * vy + vz * vz;
        if (vv > v2) v2 = vv;
        own += hup(q[6] >> 16);
        for (int c = 0; c < 3; c++) { b.lo[c] = x[c] < b.lo[c] ? x[c] : b.lo[c]; b.hi[c] = x[c] > b.hi[c] ? x[c] : b.hi[c]; }
    }
    s->births = had + got; s->births_at = at; s->live += got;
    p->n_words = at + s->births * FXG_BIRTH_WORDS;
    M.st.births += got;
    if (!got) return 0;
    own /= (float)got;
    if (own > 0.0f && own < 1e5f) s->own = s->own > 0.0f ? 0.8f * s->own + 0.2f * own : own;
    const float v = sqrtf(v2);
    if (v > s->reach) s->reach = v < 20000.0f ? v : 20000.0f;
    for (int c = 0; c < 3; c++) { b.lo[c] += (float)s->org[c]; b.hi[c] += (float)s->org[c]; }
    born_box* o = s->n_born ? &s->born[s->n_born - 1u] : NULL;
    if (o && (o->serial == b.serial || s->n_born == BORN)) {
        for (int c = 0; c < 3; c++) { if (b.lo[c] < o->lo[c]) o->lo[c] = b.lo[c]; if (b.hi[c] > o->hi[c]) o->hi[c] = b.hi[c]; }
        o->serial = b.serial;
    } else s->born[s->n_born++] = b;
    return (int)got;
}

/* ---- what is known of an emitter ------------------------------------------------------------------------------------------- */
static int bounds(const fx_slot* s, float lo[3], float hi[3])
{
    if (!s->has_box && !s->n_born) return 0;
    for (int c = 0; c < 3; c++) {
        float a = 1e30f, b = -1e30f;
        if (s->has_box) { a = s->lo[c]; b = s->hi[c]; }
        for (u32 k = 0; k < s->n_born; k++) { if (s->born[k].lo[c] < a) a = s->born[k].lo[c]; if (s->born[k].hi[c] > b) b = s->born[k].hi[c]; }
        /* the measurement is some frames old: what may have moved meanwhile, and a new one's own size */
        float size = s->em.grav[3] > 0.0f ? s->em.grav[3] < 3000.0f ? s->em.grav[3] : 3000.0f : 0.0f;
        const float m = 50.0f + 0.05f * (b - a) + 0.07f * s->reach + (s->n_born ? 0.71f * size : 0.0f);
        lo[c] = a - m; hi[c] = b + m;
    }
    return 1;
}
/* the box in the world: its centre, its half diagonal, the four side planes, the eye */
static int seen_box(fx_slot* s, const fxg_globals* g, float* mid, float* half, pc_fx_box* box)
{
    float lo[3], hi[3], c[3], e[3], w[3], x[3];
    *mid = *half = 0;
    memset(box, 0, sizeof *box);
    if (!s->has_em || !bounds(s, lo, hi)) return 0;
    for (int k = 0; k < 3; k++) { c[k] = 0.5f * (lo[k] + hi[k]) - (float)s->org[k]; e[k] = 0.5f * (hi[k] - lo[k]); }
    float d2 = 0, h2 = 0;
    for (int r = 0; r < 3; r++) {
        const float* m = s->em.lm[r];
        w[r] = m[0] * c[0] + m[1] * c[1] + m[2] * c[2] + m[3];
        x[r] = fabsf(m[0]) * e[0] + fabsf(m[1]) * e[1] + fabsf(m[2]) * e[2];
        d2 += (w[r] - g->eye[r]) * (w[r] - g->eye[r]); h2 += x[r] * x[r];
    }
    if (!(d2 < 1e30f) || !(h2 < 1e30f)) { box->half[0] = -1.0f; return 1; }                    /* no idea: drawn */
    *mid = sqrtf(d2); *half = sqrtf(h2);
    memcpy(box->at, w, sizeof w); memcpy(box->half, x, sizeof x);
    if (*mid - *half < NEAR_CM) return 1;
    for (int k = 0; k < 4; k++) {
        const float* p = g->plane[k];
        if (p[0] * w[0] + p[1] * w[1] + p[2] * w[2] - p[3] + fabsf(p[0]) * x[0] + fabsf(p[1]) * x[1] + fabsf(p[2]) * x[2] < 0.0f) return 0;
    }
    return 1;
}
/* the side of a large particle of it: the size's curve at three ages, its own size and the matrix's scale on top */
static float typical(const fx_slot* s)
{
    const float* c = s->em.size;
    float most = 0;
    for (int k = 1; k <= 3; k++) {
        const float t = 0.25f * (float)k, p = c[0] + t * c[1] + t * t * c[2], q = p < s->em.grav[3] ? p : s->em.grav[3], z = q > c[3] ? q : c[3];
        if (z > most) most = z;
    }
    most *= s->own * s->em.mixb[2];
    return most > 0.0f ? most < 1e5f ? most : 1e5f : 0.0f;
}
static void distances(const fx_slot* s, const fxg_globals* g, float mid, float half, float* dn, float* df)
{
    float n = mid - half, f = mid + half;
    if (s->has_d) {                                                  /* as measured, moved by what the centre moved since */
        const float by = mid - s->d_mid;
        float a = s->d_near + by, b = s->d_far + by;
        int in = 1;
        for (u32 k = 0; k < s->n_born && in; k++) {                  /* and the new ones, if they are born among the others */
            const born_box* o = &s->born[k];
            float d2 = 0, h2 = 0;
            for (int c = 0; c < 3; c++) in &= o->lo[c] >= s->lo[c] - 1.0f && o->hi[c] <= s->hi[c] + 1.0f;
            for (int r = 0; r < 3 && in; r++) {
                const float* m = s->em.lm[r];
                float w = m[3] - g->eye[r], x = 0;
                for (int c = 0; c < 3; c++) { w += m[c] * (0.5f * (o->lo[c] + o->hi[c]) - (float)s->org[c]); x += fabsf(m[c]) * 0.5f * (o->hi[c] - o->lo[c]); }
                d2 += w * w; h2 += x * x;
            }
            if (!in || !(d2 < 1e30f) || !(h2 < 1e30f)) { in = 0; break; }
            const float d = sqrtf(d2), h = sqrtf(h2);
            if (d - h < a) a = d - h;
            if (d + h > b) b = d + h;
        }
        if (in && a > n) n = a;
        if (in && b < f) f = b;
    }
    if (!(n > 0.0f)) n = 0;
    if (!(f > n + 1.0f)) f = n + 1.0f;
    *dn = n; *df = f;
}
/* The distances an emitter may be cut at are lines all emitters share: whole multiples of GRID << k cm. Two of them at the same
 * place (a mission's sign is two: the ring and its shine) then lie between the same two lines in every frame, and which one is
 * drawn first is the game's own rule for the same distance, the batch's number (job203.c). Cut at distances of its own, each came
 * first in some frames: the sign flashed ten times a second. k grows at once and shrinks after a second, so that it stands still. */
#define GRID 8.0f
static float lines(fx_slot* s, int32_t now, float n, float f, float* top)
{
    u32 k = 0;
    while (k < 40u && ((f - n) > (float)(FXG_EDGES - 2u) * GRID * (float)(1ull << k) || f > 4.0e6f * GRID * (float)(1ull << k))) k++;
    if (k >= s->grid || now - s->grid_at > 1440 || now < s->grid_at) { s->grid = k; s->grid_at = now; }
    const float by = GRID * (float)(1ull << s->grid);
    *top = ceilf(f / by) * by;
    return by;
}
void pc_fx_look(int slot, pc_fx_view* v)
{
    fx_slot* s = &M.slot[slot];
    memset(v, 0, sizeof *v);
    if (!s->used) return;
    expire(s, M.now);
    v->live = s->live;
    float mid, half, n, f;
    pc_fx_box bx;
    v->visible = s->visible = seen_box(s, &open_packet()->g, &mid, &half, &bx);
    if (!bounds(s, v->lo, v->hi)) return;
    distances(s, &open_packet()->g, mid, half, &n, &f);
    v->near2 = n * n; v->far2 = f * f;
}

/* ---- the measurements ------------------------------------------------------------------------------------------------------ */
void pc_fx_results(const uint32_t* rb, uint32_t n)
{
    const u32 w = s_res_w;
    if (!s_res || !n || n > PC_FX_SLOTS) return;
    if (w - LOAD(&s_res_r) >= RES) { ADD(&s_res_lost, 1); return; }  /* (main stands still) */
    fx_res* r = &s_res[w % RES];
    r->n = n;
    memcpy(r->rb, rb, (size_t)n * FXG_RB_WORDS * 4u);
    STORE(&s_res_w, w + 1u);
}
static void take_results(void)
{
    const u32 end = LOAD(&s_res_w);
    for (u32 q = s_res_r; q != end; q++) {
        const fx_res* r = &s_res[q % RES];
        for (u32 k = 0; k < r->n; k++) {
            const u32* b = r->rb + FXG_RB_WORDS * k;
            const u32 i = b[0] & 0xFFFFu, serial = b[11];
            if (i >= PC_FX_SLOTS || !M.slot[i].used || (b[0] >> 16) != M.slot[i].gen) continue;     /* it is another emitter's slot by now */
            fx_slot* s = &M.slot[i];
            M.st.results++; M.st.hits += b[10] >> 16;
            u32 keep = 0;
            for (u32 x = 0; x < s->n_born; x++) if ((int32_t)(s->born[x].serial - serial) > 0) s->born[keep++] = s->born[x];
            s->n_born = keep;
            if (!b[10]) { s->has_box = s->has_d = 0; continue; }     /* none alive then */
            float f[8];
            memcpy(f, b + 2, 32);
            int ok = 1;
            for (int c = 0; c < 6; c++) ok &= fin(f[c]) && fabsf(f[c]) < 1e8f;
            ok = ok && f[0] <= f[3] && f[1] <= f[4] && f[2] <= f[5];
            if (!ok) {
                /* (all of them still to be born: the box is empty, not wrong) */
                if (!(f[0] > 1e38f && f[3] < -1e38f)) M.st.bad_results++;
                continue;
            }
            for (int c = 0; c < 3; c++) { s->lo[c] = f[c] + (float)s->org[c]; s->hi[c] = f[3 + c] + (float)s->org[c]; }
            s->has_box = 1; s->has_d = 0;
            if (b[1] && M.hist[serial % ORDERS].serial == serial) {
                if (fin(f[6]) && fin(f[7]) && f[6] >= 0.0f && f[7] >= f[6] && f[7] < 1e24f) {
                    s->d_near = sqrtf(f[6]); s->d_far = sqrtf(f[7]); s->d_mid = M.hist[serial % ORDERS].mid[i]; s->has_d = 1;
                } else M.st.bad_results++;
            }
        }
        STORE(&s_res_r, q + 1u);
    }
}

int g_pc_fx_reach;                                                  /* .. 1: and nothing of it within his arms' reach */
float g_pc_fx_near;                                                  /* first person (pc_fp.c): 0 .. 1 */
/* ---- a frame -------------------------------------------------------------------------------------------------------------- */
int pc_fx_frame(const uint8_t* S, const uint8_t* picture)
{
    if (!M.ok) return 0;
    take_results();
    if (LOAD(&s_lists_bad) > 0) __atomic_sub_fetch(&s_lists_bad, 1, __ATOMIC_ACQ_REL);
    fxg_globals g;
    pc_fx_build_globals(S, &g);
    float q = 0;
    for (int k = 0; k < 3; k++) q += g.look[k] * g.look[k];
    int ok = q > 1e-6f && q < 1e6f;
    for (u32 k = 0; k < offsetof(fxg_globals, misc) / 4u; k++) {
        const float f = ((const float*)&g)[k];
        if (!fin(f) || fabsf(f) > BOUND) { if (k < 28u) ok = 0; ((float*)&g)[k] = fin(f) ? (f > 0 ? BOUND : -BOUND) : 0.0f; M.st.cleaned++; }
    }
    pc_fx_packet* p = open_packet();
    if (!ok) {                                                       /* (no camera: a loading screen) the last one's; the time goes on */
        const int32_t t = g.misc[0];
        M.st.bad_view++;
        if (M.view && t > M.now && t - M.now <= 1440) M.now = p->g.misc[0] = t;
        return 0;
    }
    M.now = g.misc[0];
    g.misc[1] = (int32_t)M.open;
    g.ramp0[3] = 0; g.eye[3] = g_pc_fx_near + (g_pc_fx_reach && g_pc_fx_near > 0.0f ? 2.0f : 0.0f);
    g.misc[3] = 0;                                                   /* the picture stands at the data's start, its place is always kept */
    if (!picture) g.misc[2] &= ~(int32_t)FXG_PIC;
    else if (g.misc[2] & (int32_t)FXG_PIC) memcpy(p->data, picture, PIC_WORDS * 4u);
    p->g = g;
    M.view = 1;
    return 1;
}

static void check_packet(const pc_fx_packet* p)
{
    u32 bad = 0;
    for (u32 k = 0; k < offsetof(fxg_globals, misc) / 4u; k++) { const float f = ((const float*)&p->g)[k]; bad += !fin(f) || fabsf(f) > BOUND; }
    for (u32 k = 0; k < 2u * FXG_MAX_PER * 4u; k++) bad += !fin(p->g.corner[0][0][k]);
    for (u32 n = 0; n < p->n_em; n++) {
        const fxg_em* e = &p->em[n];
        for (u32 k = 0; k < offsetof(fxg_em, a) / 4u; k++) { const float f = ((const float*)e)[k]; bad += !fin(f) || fabsf(f) > BOUND; }
        for (u32 k = 0; k < 16; k++) { const float f = e->edge[k >> 2][k & 3]; bad += !fin(f) || f < 0.0f || (k && f > e->edge[(k - 1) >> 2][(k - 1) & 3]); }
        bad += e->a[0] >= PC_FX_SLOTS || e->a[1] > FXG_SLOT || (e->a[2] & 15u) > 5u || (e->a[3] & 255u) > FXG_MAX_PER || e->b[2] > COLL_MAX;
        bad += e->b[1] + e->b[0] * FXG_BIRTH_WORDS > p->n_words || e->b[3] + e->b[2] * FXG_COLL_WORDS > p->n_words;
        bad += (e->c[0] + e->a[1] * (e->a[3] & 255u)) * FXG_VTX_ROWS > PC_FX_ROWS || e->c[1] + e->a[1] * FXG_REC_ROWS > PC_FX_ROWS;
        bad += (int32_t)e->c[2] > p->g.misc[0];
        for (u32 b = 0; b < e->b[0]; b++) {
            const u32* w = p->data + e->b[1] + b * FXG_BIRTH_WORDS;
            for (int c = 0; c < 3; c++) bad += !(fabsf(flt(w[c])) <= 1e7f);
            bad += w[8] >= FXG_SLOT || !(e->mask[w[8] >> 7][w[8] >> 5 & 3u] >> (w[8] & 31u) & 1u);
        }
        for (u32 c = 0; c < e->b[2] * FXG_COLL_WORDS; c++) { const float f = flt(p->data[e->b[3] + c]); bad += !fin(f) || fabsf(f) > BOUND; }
    }
    M.st.checked++;
    if (bad) {
        M.st.check_bad += bad;
        static int said;
        if (said < 8) { said++; fprintf(stderr, "[fxgpu] CHECK: packet %u (%u emitters, %u words) has %u values out of bounds\n", p->serial, p->n_em, p->n_words, bad); }
    }
}

int pc_fx_publish(void)
{
    if (!M.ok || !M.view || !M.n_used) return 0;
    if (M.open + 1u - LOAD(&s_done) > RING) { M.st.kept_back++; return 0; }      /* the next one's memory is still read */
    pc_fx_packet* p = open_packet();
    for (u32 k = 0; k < 2; k++) memcpy(p->g.corner[k], s_corner[k].at, sizeof p->g.corner[k]);
    fx_order* o = &s_order[M.open % ORDERS];
    memset(p->where, 0xFF, sizeof p->where);
    STORE(&o->serial, 0u);
    memset(o->in, 0, sizeof o->in);
    M.hist[M.open % ORDERS].serial = M.open;
    p->n_em = 0;
    static float far_of[PC_FX_SLOTS];
    static uint16_t who[PC_FX_SLOTS];
    u32 rows = 0;
    for (u32 i = 0; i < PC_FX_SLOTS; i++) {
        fx_slot* s = &M.slot[i];
        if (!s->used || !s->has_em) continue;
        expire(s, M.now);
        const int fresh = s->packet == M.open;
        if (!fresh) s->births = 0;
        if (!s->live) { s->births = 0; continue; }
        float mid, half, n, f;
        pc_fx_box bx;
        s->visible = seen_box(s, &p->g, &mid, &half, &bx);
        M.hist[M.open % ORDERS].mid[i] = mid;
        if (!s->visible && !fresh) continue;                         /* out of view and out of turn: it stands still, unseen */
        const u32 per = s_corner[s->shape].per;
        fxg_em* e = &p->em[p->n_em];
        if (p->n_words + s->ncol * FXG_COLL_WORDS > p->cap_words) { M.st.declined++; continue; }
        *e = s->em;
        e->a[0] = i; e->a[1] = s->high; e->a[3] = per | s->shape << 8;
        if (!s->visible) e->a[2] |= FXG_NODRAW << 8;
        e->b[0] = s->births; e->b[1] = s->births ? s->births_at : 0u;
        e->b[2] = s->ncol; e->b[3] = p->n_words;
        if (s->ncol) { memcpy(p->data + p->n_words, M.coll[i], (size_t)s->ncol * FXG_COLL_WORDS * 4u); p->n_words += s->ncol * FXG_COLL_WORDS; }
        e->c[0] = e->c[1] = 0; e->c[2] = (u32)(s->ran && s->last <= M.now ? s->last : M.now); e->c[3] = i | s->gen << 16;
        memcpy(e->mask, s->mask, sizeof e->mask);
        bx.size = typical(s); bx.live = s->live;
        p->box[p->n_em] = bx;
        distances(s, &p->g, mid, half, &n, &f);
        const float moved = 0.07f * s->reach;                        /* (measured some frames ago; what stands still needs no room) */
        n = n > moved ? n - moved : 0.0f; f += moved;
        float top;
        const float by = lines(s, M.now, n, f, &top);
        for (u32 k = 0; k < FXG_EDGES; k++) {                        /* the first: nothing of it is farther */
            const float d = top - (float)k * by;
            o->edge[i][k] = e->edge[k >> 2][k & 3u] = d > 0.0f ? d * d : 0.0f;
        }
        { const float d = floorf(n / by) * by; o->nearest[i] = d * d; }
        s->last = M.now; s->ran = 1;
        p->where[i] = (uint16_t)p->n_em;
        o->in[i] = (uint8_t)s->visible;
        who[p->n_em] = (uint16_t)i; far_of[p->n_em] = n;
        if (s->visible) rows += s->high * (per * FXG_VTX_ROWS + FXG_REC_ROWS); else M.st.hidden++;
        p->n_em++;
    }
    /* more than a frame's vertices: the farthest are left out of the picture (they go on moving) */
    while (rows > PC_FX_ROWS) {
        u32 far = 0; float d = -1.0f;
        for (u32 k = 0; k < p->n_em; k++) if (!(p->em[k].a[2] & FXG_NODRAW << 8) && far_of[k] > d) { d = far_of[k]; far = k; }
        if (d < 0.0f) break;
        rows -= p->em[far].a[1] * ((p->em[far].a[3] & 255u) * FXG_VTX_ROWS + FXG_REC_ROWS);
        p->em[far].a[2] |= FXG_NODRAW << 8;
        o->in[who[far]] = 0;
        M.st.crowded++;
    }
    u32 v = 0, r = 0;
    for (u32 k = 0; k < p->n_em; k++) if (!(p->em[k].a[2] & FXG_NODRAW << 8)) { p->em[k].c[0] = v; v += p->em[k].a[1] * (p->em[k].a[3] & 255u); }
    for (u32 k = 0; k < p->n_em; k++) if (!(p->em[k].a[2] & FXG_NODRAW << 8)) { p->em[k].c[1] = v * FXG_VTX_ROWS + r; r += p->em[k].a[1] * FXG_REC_ROWS; }
    p->n_rows = v * FXG_VTX_ROWS + r;
    if (!p->n_em) { p->n_words = PIC_WORDS; return 0; }                      /* nothing alive: the same packet serves the next frame */
    if (M.check) check_packet(p);
    M.st.packets++; M.st.emitters += p->n_em;
    STORE(&o->serial, M.open);
    STORE(&s_pub, M.open);
    M.open++;
    pc_fx_packet* q = open_packet();
    q->serial = M.open; q->n_em = q->n_rows = 0; q->n_words = PIC_WORDS;
    q->g = p->g; q->g.misc[2] &= ~(int32_t)FXG_PIC; q->g.misc[1] = (int32_t)M.open;
    return 1;
}

/* ---- job 203 -------------------------------------------------------------------------------------------------------------- */
static const fx_order* order_of(uint32_t handle, u32* slot)
{
    *slot = handle & 1023u;
    if (!s_order || handle < PC_FX_HANDLE) return NULL;
    const u32 s16 = handle >> 10 & 0xFFFFu;
    const u32 pub = LOAD(&s_pub), back = (pub - s16) & 0xFFFFu;      /* how many packets ago */
    if (!pub || back >= ORDERS - 1u || back >= pub) { if (back > 0xFFFFu - RING) pc_fx_note(PC_FX_EARLY); return NULL; }
    const fx_order* o = &s_order[(pub - back) % ORDERS];
    return LOAD(&o->serial) == pub - back && o->in[*slot] ? o : NULL;
}
int pc_fx_there(uint32_t handle) { u32 i; return order_of(handle, &i) != NULL; }
int pc_fx_range(uint32_t handle, float* far2, float* near2)
{
    u32 i;
    const fx_order* o = order_of(handle, &i);
    if (!o) return 0;
    *far2 = o->edge[i][0]; *near2 = o->nearest[i];
    return 1;
}
uint32_t pc_fx_cut(uint32_t handle, uint32_t start, float next, float* dist)
{
    u32 i;
    const fx_order* o = order_of(handle, &i);
    *dist = 0;
    if (!o) return PC_FX_WHOLE;
    for (u32 q = start + 1u; q < PC_FX_WHOLE; q++)
        if (o->edge[i][q - 1u] <= next) { *dist = o->edge[i][q - 1u]; return q; }
    return PC_FX_WHOLE;
}
void pc_fx_refused(void) { STORE(&s_lists_bad, 300); }

/* ---- the draw thread ------------------------------------------------------------------------------------------------------- */
const pc_fx_packet* pc_fx_next(uint32_t handle)
{
    const u32 pub = LOAD(&s_pub), ran = s_ran;
    if (ran == pub) return NULL;
    if (handle) {
        const u32 back = (pub - (handle >> 10 & 0xFFFFu)) & 0xFFFFu;
        if (back >= RING || (int32_t)(pub - back - ran) <= 0) return NULL;       /* not handed over, or run already */
    } else if (pub - ran <= 2u) return NULL;                         /* (its draws may still come) */
    return &M.pk[(ran + 1u) % RING];
}
int pc_fx_current(uint32_t handle)
{
    if (((handle >> 10) & 0xFFFFu) == (s_ran & 0xFFFFu) && s_ran) return 1;
    ADD(&s_stale, 1);
    return 0;
}
void pc_fx_packet_done(uint32_t serial) { s_ran = serial; STORE(&s_done, serial); }

int  pc_fx_gpu_ready(void) { return LOAD(&s_gpu_ready); }
void pc_fx_gpu_set(int ready) { STORE(&s_gpu_ready, ready); }

void pc_fx_stats_get(pc_fx_stats* out)
{
    *out = M.st;
    out->stale = __atomic_load_n(&s_stale, __ATOMIC_RELAXED);
    out->results_lost = __atomic_load_n(&s_res_lost, __ATOMIC_RELAXED);
    for (int k = 0; k < PC_FX_NOTES; k++) out->note[k] = __atomic_load_n(&s_note[k], __ATOMIC_RELAXED);
}
