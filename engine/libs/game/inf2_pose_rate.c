/*
 * inf2_pose_rate.c -- a character's pose is computed when it is the character's turn (track C1c, item 1;
 * work/maps/pc-game-blueprint.md P1). Title knowledge for the v1.04 EBOOT.
 *
 * The PS3 kicked a pose job (218) for every character in every frame, near or far, seen or not. Here the world clock says
 * whose turn it is (wc_peek: inf2_worldclock.h, on every PC), and a character left out keeps its last pose whole: no job, no
 * palette, no flip, no re-rooting. Between two poses the renderer blends (pc_skin.h).
 *
 * Where: the slot of 0x00032C04(a), "this frame's pose" of the animation object a, in front of whatever is in it already (the
 * module's PC code, PS3_PC_POSE, or the translated function). It has to be in front, not at the job's kick 0xF3DE8 as the old
 * half-rate cut was: by the kick the palette records have changed places and the older one, which the blend starts from
 * (pc_skin.c pose_save), is written over.
 *
 * A held character, in place of all of 0x32C04:
 *   - nothing of its layers either (the walk 0x30158): fades and weights are made from the clock's ticks, so the next walk
 *     finds them right, and it tells the footsteps that went by (natives/main/steps_passed.h). Clip ends and markers come
 *     from the clips' clocks (0x2E644), which run in every frame for everybody;
 *   - "nothing is out" in the token (+0x610 = 0xFF), +0x66C stays 0: 0x32F24 says done in the same pass, nobody waits;
 *   - its root did not move (the usual case: it moves in the same turns): nothing is written but the stamp +0x1D4, which
 *     tells 0x32D444 that the bones stand where the root is;
 *   - its root moved all the same (it rides on something, it was pushed): the world bones (+0xF8: attachments, hit boxes)
 *     go with it, and the palette by the game's own 0x32BF14, which pc_skin.c knows as "moved after its pose".
 * Hidden characters (WC_HIDDEN: out of view and not near) are not posed in their turns either: only the walk runs then, for the
 * footsteps and the clips that faded out (no layer left = the game's own way for that, 0x2D220). In view again, hit, aimed at:
 * another tier, due in that same frame. One pose in 2 s is made all the same, so that hit boxes and shadows are never far off.
 *
 * Never held: whoever else is due; a pause (the clock says due then); no pose of ours yet, another body, rig or model at the
 * address, a record somebody else has written; a pose older than 0.25 s; a root that cannot be undone. Those run as always.
 *
 * Without the blend (pc_skin_blending() == 0: its switch is off, or it is not in this build) a lower rate can be seen, so only
 * hidden characters are held, and far ones on small CPUs (what inf2_farwork.c did there before the clock).
 *
 *   PS3_PC_POSE_RATE  1 (default) as above; 0 = every pose in every frame; 2 = as 1, and far and near alike without the blend
 *   PS3_PC_POSE_HIDDEN 1 (default); 0 = hidden characters are posed in their turns (7.5 a second)
 *   PS3_PC_POSE_EVENTS 1 (default); 0 = the walk in every frame and only the segment found, as the game (pose_commands.cpp too)
 * Off too with PS3_PC_WORLDCLOCK=0 (then inf2_farwork.c decides, as before) and with an explicit PS3_CRIT_HALFANIM.
 * One "[pose-rate]" line every 30 s: poses computed and held, by tier, and why a character out of turn was computed.
 */
#include "../../include/ps3emu/pc_stats.h"
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/ps3_module.h"
#include "inf2_worldclock.h"

#include <smmintrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern uint8_t* vm_base;
int ps3_host_small_cpu(void);                         /* runtime/platform/host_place.c */
unsigned long long ps3_ms_now(void);
int inf2_dlogic_half_on(void);                        /* inf2_dlogic.c: the old half-rate cut is on */
int pc_skin_blending(void) __attribute__((weak));     /* pc_skin.h (track W2b); absent = no blend */

#define TOC 0x009DB730u
#define NOW_AT 0x00A2C504u                            /* the game clock's "now", 1440 ticks a second */
#define JOBS_AT 0x0099F694u
#define OLDEST 360u                                   /* 0.25 s of them: the longest step the clock gives */
#define OLDEST_HIDDEN 2880u

typedef uint32_t __attribute__((aligned(1))) pr_u32u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const pr_u32u*)(vm_base + ea)); }
static inline void W32(uint32_t ea, uint32_t v) { *(volatile pr_u32u*)(vm_base + ea) = __builtin_bswap32(v); }
static inline uint8_t R8(uint32_t ea) { return *(volatile const uint8_t*)(vm_base + ea); }
static inline void W8(uint32_t ea, uint8_t v) { *(volatile uint8_t*)(vm_base + ea) = v; }
static inline int gok(uint32_t ea) { return ea >= 0x10000u && ea < 0xF0000000u; }

/* ---- matrices: row vectors, the place in row 3, as the game keeps them ---------------------------------------------------- */
typedef struct { float m[4][4]; } mat;
static mat load_mat(uint32_t ea)
{
    const __m128i turn = _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
    mat r;
    for (int i = 0; i < 4; i++) _mm_storeu_si128((__m128i*)r.m[i], _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(vm_base + ea + 16u * (uint32_t)i)), turn));
    return r;
}
/* what takes a point from the old root to the new one: (p - old place) x turn + new place. 0 = the old one cannot be undone,
 * or a number in one of them is no place in the world (NaN fails every test) */
static int root_step(const mat* o, const mat* n, float turn[3][4])
{
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 4; k++) {
            const float most = i == 3 ? 1.0e7f : 1.0e3f, w = i == 3 ? 1.0f : 0.0f;
            if (k == 3 ? !(o->m[i][3] == w && n->m[i][3] == w)
                       : !(o->m[i][k] > -most && o->m[i][k] < most && n->m[i][k] > -most && n->m[i][k] < most)) return 0;
        }
#define A(i, k) ((double)o->m[i][k])
    const double c0 = A(1, 1) * A(2, 2) - A(1, 2) * A(2, 1), c1 = A(1, 2) * A(2, 0) - A(1, 0) * A(2, 2), c2 = A(1, 0) * A(2, 1) - A(1, 1) * A(2, 0);
    const double det = A(0, 0) * c0 + A(0, 1) * c1 + A(0, 2) * c2;
    if (!(det > 1e-9 || det < -1e-9)) return 0;
    const double q = 1.0 / det;
    const double v[3][3] = { { c0 * q, (A(0, 2) * A(2, 1) - A(0, 1) * A(2, 2)) * q, (A(0, 1) * A(1, 2) - A(0, 2) * A(1, 1)) * q },
                             { c1 * q, (A(0, 0) * A(2, 2) - A(0, 2) * A(2, 0)) * q, (A(0, 2) * A(1, 0) - A(0, 0) * A(1, 2)) * q },
                             { c2 * q, (A(0, 1) * A(2, 0) - A(0, 0) * A(2, 1)) * q, (A(0, 0) * A(1, 1) - A(0, 1) * A(1, 0)) * q } };
#undef A
    for (int i = 0; i < 3; i++) {
        for (int k = 0; k < 3; k++) {
            const double x = v[i][0] * (double)n->m[0][k] + v[i][1] * (double)n->m[1][k] + v[i][2] * (double)n->m[2][k];
            if (!(x > -1.0e6 && x < 1.0e6)) return 0;
            turn[i][k] = (float)x;
        }
        turn[i][3] = 0.0f;
    }
    return 1;
}
/* the world matrices 1 .. n-1 at ea go with the root; the 4th column stays as it is */
static void carry_bones(uint32_t ea, uint32_t n, const mat* o, const mat* to, const float turn[3][4])
{
    const __m128i swap = _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
    const __m128 t0 = _mm_loadu_ps(turn[0]), t1 = _mm_loadu_ps(turn[1]), t2 = _mm_loadu_ps(turn[2]);
    const __m128 from = _mm_blend_ps(_mm_loadu_ps(o->m[3]), _mm_setzero_ps(), 8), place = _mm_blend_ps(_mm_loadu_ps(to->m[3]), _mm_setzero_ps(), 8);
    for (uint32_t b = 1; b < n; b++) {
        uint8_t* p = vm_base + ea + 64u * b;
        for (int i = 0; i < 4; i++) {
            const __m128 r = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(p + 16 * i)), swap));
            const __m128 a = i == 3 ? _mm_sub_ps(r, from) : r;
            __m128 v = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(a, a, 0x00), t0), _mm_mul_ps(_mm_shuffle_ps(a, a, 0x55), t1)), _mm_mul_ps(_mm_shuffle_ps(a, a, 0xAA), t2));
            if (i == 3) v = _mm_add_ps(v, place);
            _mm_storeu_si128((__m128i*)(p + 16 * i), _mm_shuffle_epi8(_mm_castps_si128(_mm_blend_ps(v, r, 8)), swap));
        }
    }
}

/* ---- the last pose computed for an animation object (main thread) ----------------------------------------------------------- */
typedef struct {
    uint32_t a, model, body, rig;                     /* whose it is */
    uint32_t slot, pal, serial, tick;                 /* the palette record as the pose, or our own carrying, left it */
    uint32_t now;                                     /* when it was computed; have = 0: there is none */
    int have;
} last_t;
#define LAST_N 4096u                                  /* a power of two; full = whoever was posed longest ago goes (it is computed again) */
static last_t s_last[LAST_N];
static last_t* last_of(uint32_t a, uint32_t now)
{
    uint32_t i = (a >> 4) * 2654435761u >> 20, old = i;
    for (int k = 0; k < 32; k++, i = (i + 1u) & (LAST_N - 1u)) {
        if (s_last[i].a == a) return &s_last[i];
        if (!s_last[i].a) { old = i; break; }
        if (now - s_last[i].now > now - s_last[old].now) old = i;
    }
    memset(&s_last[old], 0, sizeof s_last[old]);
    s_last[old].a = a;
    return &s_last[old];
}
static uint32_t rig_of(uint32_t a) { const uint32_t x = R32(a + 0x614u); return gok(x) ? R32(x + 0x14u) : 0u; }
static void record_seen(last_t* l, uint32_t m)
{
    l->slot = R8(m + 0x11Eu);
    const uint32_t r = m + 0x1F0u + 96u * (l->slot & 1u);
    l->pal = R32(r + 0x48u); l->serial = R32(r + 0x40u); l->tick = R32(r + 0x44u);
}

enum { Y_DUE, Y_NOBLEND, Y_NONE, Y_OTHER, Y_RECORD, Y_OLD, Y_ROOT, Y_N };
static const char* const kWhy[Y_N] = { "its turn", "no blend", "no pose yet", "another body or rig", "its record was written", "too old", "a root that cannot be undone" };
static uint64_t s_ran[4], s_held[4], s_why[Y_N], s_moved, s_nolayer, s_walks;     /* by tier (wc_tier_t) */
static int s_mode, s_small, s_hidden, s_events;
static volatile int s_paused_by_switch;
static ppu_hook_fn s_next;

typedef struct { mat root; mat stood; float turn[3][4]; uint32_t bones, n; int bones_move, pal_moves, due; } hold_t;
/* may this character keep its pose in this frame? Reads only. */
static int may_hold(uint32_t a, uint32_t m, const last_t* l, uint32_t now, hold_t* h)
{
    const int tier = wc_tier(m), events_only = s_hidden && tier == WC_HIDDEN;
    h->due = wc_peek(m);
    if (h->due && !events_only) return Y_DUE;
    if (s_mode < 2 && tier != WC_HIDDEN && !(pc_skin_blending && pc_skin_blending()) && !(tier == WC_FAR && s_small)) return Y_NOBLEND;
    if (!l->have || R8(a + 0x66Cu)) return Y_NONE;
    if (l->model != m || l->body != R32(m + 0x14u) || l->rig != rig_of(a)) return Y_OTHER;
    const uint32_t slot = R8(m + 0x11Eu), r = m + 0x1F0u + 96u * (slot & 1u);
    if (slot > 1u || slot != l->slot || R32(r + 0x48u) != l->pal || R32(r + 0x40u) != l->serial || R32(r + 0x44u) != l->tick) return Y_RECORD;
    if (now - l->now >= (events_only ? OLDEST_HIDDEN : OLDEST)) return Y_OLD;         /* (a clock that went back too) */
    h->bones = R32(m + 0xF8u); h->n = R32(m + 0xFCu);
    if (!gok(h->bones) || h->n < 1u || h->n > 1025u) return Y_ROOT;
    h->bones_move = memcmp(vm_base + h->bones, vm_base + m + 0xB0u, 64) != 0;
    h->pal_moves = memcmp(vm_base + r, vm_base + m + 0xB0u, 64) != 0;
    if (h->bones_move || h->pal_moves) {
        float unused[3][4];
        h->root = load_mat(m + 0xB0u); h->stood = load_mat(h->bones);
        const mat drawn = load_mat(r);
        if (!root_step(&h->stood, &h->root, h->turn) || !root_step(&drawn, &h->root, unused)) return Y_ROOT;
    }
    return -1;
}

typedef void (*gfn)(ppu_context*);
enum { G_BLOCK, G_WALK, G_NOLAYER, G_CARRY, G_N };
static const uint32_t kGame[G_N] = { 0x000F35E0u, 0x00030158u, 0x0002D220u, 0x0032BF14u };
static gfn s_game[G_N];
/* the game's functions a held frame may need, looked up once; one missing: nothing is ever held */
static int game_ready(void)
{
    static int is = -1;
    if (is < 0) {
        is = 1;
        for (int i = 0; i < G_N; i++)
            if (!(s_game[i] = (gfn)ps3_module_ppu_fn(kGame[i]))) { is = 0; fprintf(stderr, "[pose-rate] off: the game module has no function at 0x%08X\n", kGame[i]); }
    }
    return is;
}
static void game(ppu_context* c, int which, uint32_t lr)
{
    c->gpr[2] = TOC; c->lr = lr;
    ppu_hook_call(c, (ppu_hook_body)s_game[which]);
}
static void report(void)
{
    static unsigned long long next;
    static uint32_t k;
    static uint64_t lr[4], lh[4], ly[Y_N], lm, lw;
    if ((++k & 63u) != 0) return;
    const unsigned long long t = ps3_ms_now();
    if (!next) { next = t + 30000ull; return; }
    if (t < next) return;
    next = t + 30000ull;
    char why[320]; int n = 0;
    why[0] = 0;
    for (int i = Y_NOBLEND; i < Y_N; i++)
        if (s_why[i] != ly[i] && n < (int)sizeof why - 60) n += snprintf(why + n, sizeof why - (size_t)n, "%s %s %llu", n ? "," : "", kWhy[i], (unsigned long long)(s_why[i] - ly[i]));
#define D(x, l, i) (unsigned long long)(x[i] - l[i])
    fprintf(stderr, "[pose-rate] 30s: computed / held: every frame %llu / %llu, world %llu / %llu, far %llu / %llu, hidden %llu / %llu; "
            "of the held %llu carried with their root, %llu walked for their events; out of turn yet computed:%s\n", D(s_ran, lr, 0), D(s_held, lh, 0), D(s_ran, lr, 1), D(s_held, lh, 1),
            D(s_ran, lr, 2), D(s_held, lh, 2), D(s_ran, lr, 3), D(s_held, lh, 3), (unsigned long long)(s_moved - lm), (unsigned long long)(s_walks - lw), n ? why : " none");
#undef D
    memcpy(lr, s_ran, sizeof lr); memcpy(lh, s_held, sizeof lh); memcpy(ly, s_why, sizeof ly); lm = s_moved; lw = s_walks;
}

/* pc_stats.h: poses made and kept, summed once per game frame */
static uint64_t *s_st_made, *s_st_kept;
static void stats_frame(uint32_t now)
{
    static uint32_t at;
    static uint64_t made, kept;
    if (now == at) return;
    at = now;
    const uint64_t m = s_ran[0] + s_ran[1] + s_ran[2] + s_ran[3], k = s_held[0] + s_held[1] + s_held[2] + s_held[3];
    pc_stat_add(s_st_made, m - made); pc_stat_add(s_st_kept, k - kept);
    made = m; kept = k;
}
/* the switches, live: off = every call goes the way of a due frame. Nothing is held back: a kept pose is used again only
 * while the character's record is the one last seen and young enough (may_hold). */
static void set_pose_rate(int on) { __atomic_store_n(&s_paused_by_switch, !on, __ATOMIC_RELAXED); }
static void set_pose_hidden(int on) { __atomic_store_n(&s_hidden, on != 0, __ATOMIC_RELAXED); }
static void hook_32C04(ppu_context* c, ppu_hook_body body)
{
    const uint32_t a = (uint32_t)c->gpr[3], m = gok(a) ? R32(a + 0x618u) : 0u;
    if (c->thread_id != 1 || !gok(m) || s_paused_by_switch || !game_ready()) { if (s_next) s_next(c, body); else ppu_hook_call(c, body); return; }
    const uint32_t now = R32(NOW_AT);
    stats_frame(now);
    const int tier = wc_tier(m) & 3;
    last_t* l = last_of(a, now);
    hold_t h;
    const int why = may_hold(a, m, l, now, &h);
    report();
    if (why >= 0) {
        s_why[why]++; s_ran[tier]++;
        if (s_next) s_next(c, body); else ppu_hook_call(c, body);
        l->have = R8(a + 0x66Cu) == 1;                /* a pose is on its way (else: no layer, the game moved the old one) */
        l->model = m; l->body = R32(m + 0x14u); l->rig = rig_of(a); l->now = now;
        record_seen(l, m);
        return;
    }
    const uint64_t lr = c->lr;
    if (h.due || !s_events) {                         /* the walk of the layers, as 0x32C04 calls it */
        s_walks++;
        c->gpr[3] = R32(JOBS_AT);
        game(c, G_BLOCK, 0x00032C54u);
        const uint64_t block = c->gpr[3];
        c->gpr[3] = a; c->gpr[4] = block;
        game(c, G_WALK, 0x00032C64u);
        if (!(uint8_t)c->gpr[3]) {                    /* no layer: the game's own way (the token, 0x32BF14, vt+0x124) */
            c->gpr[3] = a;
            game(c, G_NOLAYER, 0x00032D50u);
            c->lr = lr;
            l->have = 0; s_nolayer++; s_ran[tier]++;
            return;
        }
    }
    s_held[tier]++;
    W8(a + 0x610u, 0xFFu);
    if (h.bones_move) {
        carry_bones(h.bones, h.n, &h.stood, &h.root, (const float(*)[4])h.turn);
        memcpy(vm_base + h.bones, vm_base + m + 0xB0u, 64);
    }
    if (h.pal_moves) {
        c->gpr[3] = m; c->gpr[4] = 0;
        game(c, G_CARRY, 0x0002D248u);
        record_seen(l, m);
        s_moved++;
    }
    W32(m + 0x1D4u, R32(m + 0xF0u));
    c->lr = lr;
}

static int on_unless_0(const char* name) { const char* e = getenv(name); return !(e && e[0] == '0' && !e[1]); }
/* called once by inf2_dlogic_install, after inf2_farwork_install (the clock's); the module's hooks are in their slots already */
void inf2_pose_rate_install(void)
{
    static int done;
    if (done) return;
    done = 1;
    const char* e = getenv("PS3_PC_POSE_RATE");
    s_mode = e && *e ? atoi(e) : 1;
    const char* off = s_mode <= 0 ? "PS3_PC_POSE_RATE=0" : !wc_on() ? "PS3_PC_WORLDCLOCK=0" : inf2_dlogic_half_on() ? "PS3_CRIT_HALFANIM has the poses"
                    : !ppu_hook_exists(0x00032C04u) ? "this lift has no hook slot 0x00032C04" : NULL;
    if (off) {
        pc_switch_add("PS3_PC_POSE_RATE", "People", "far and hidden characters are posed less often", 0, NULL);
        fprintf(stderr, "[pose-rate] off (%s)\n", off); return;
    }
    s_small = ps3_host_small_cpu();
    s_hidden = on_unless_0("PS3_PC_POSE_HIDDEN");
    s_events = on_unless_0("PS3_PC_POSE_EVENTS");
    s_next = ppu_hook_get(0x00032C04u);
    if (!s_next) s_events = 0;                        /* the module's poses are off (PS3_PC_POSE=0): the game's own walk tells only the segment it finds */
    s_st_made = pc_stat_slot("People", "poses made", "character poses worked out in this frame", PC_STAT_COUNT);
    s_st_kept = pc_stat_slot("People", "poses kept", "characters that kept their last pose in this frame", PC_STAT_COUNT);
    pc_switch_add("PS3_PC_POSE_RATE", "People", "far and hidden characters are posed less often", 1, set_pose_rate);
    pc_switch_add("PS3_PC_POSE_HIDDEN", "People", "hidden characters only step through their events", s_hidden, set_pose_hidden);
    ppu_hook_set(0x00032C04u, hook_32C04);
    fprintf(stderr, "[pose-rate] a character's pose is computed in its own turns (PS3_PC_POSE_RATE=%d), hidden ones %s%s; without the GPU's blend: hidden ones%s\n",
            s_mode, s_hidden ? "only walk through their events" : "too", pc_skin_blending ? "" : "; the blend is not in this build", s_mode > 1 ? ", far and near" : s_small ? " and far ones (small CPU)" : " only");
}
