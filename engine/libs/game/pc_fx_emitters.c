/*
 * pc_fx_emitters.c -- the game's particle emitters, handed to the GPU (pc/fx, track E1a; work/maps/pc-game-blueprint.md).
 * Title knowledge for the v1.04 EBOOT. The particles themselves: libs/video/pc_fx.h.
 *
 * The PS3 ran, for every emitter in every frame: the effect's script (0x2C249C), the emitter's update (0x2C7068) and one SPU
 * job (201) that moved each particle and wrote its corners. Here an emitter has its turn at the world's rate, not the
 * screen's; in its turn the script runs with the time since its last one, and only its parameters and its new particles go to
 * the GPU. Between its turns nothing of it runs on the CPU but its place, if it hangs on something that moves.
 *
 * The game's classes: an effect actor holds nodes (+0x170, next +0x58), a particle node (vtable 0x943B28) holds emitter
 * buffers (+0x60, next +0x120) of up to 451 particles each. A buffer of ours has a slot (pc_fx.c), and in the game's memory
 *   +0xD0 the particles alive, +0xD4 / +0xD6 / +0xD8 0, +0x12C 0 (no storage), +0x138 -1 (no job to wait for)
 *   +0x104 / +0x108 the end and the "vertices": parts and a handle, what 0x2C488C hands to job 203 as a batch
 *   +0x00 .. +0x17 its box, +0x10C / +0x110 its nearest / farthest squared distance
 * so the game's own cull, submission, freeing and births (0x2C5770: room for 451 less what lives) go on as they are.
 *
 * Hooks (cheats/hooks.txt [fxgpu]), each before what is in the slot already:
 *   0x2BE9E8 (manager)            a frame of the effects begins: the view, the picture for the fades, every emitter's numbers
 *   0x2C31F0 (node, flags, a, b)  a node's step: is it its turn? If not, its last answers
 *   0x2C7068 (node)               a node's update: the PC way, or the game's
 *   0x2C4DA8 (node)               the same while the world stands (it only copies the particles to the next frame's memory)
 *   0x2C3C74 (buffer)             a buffer is given back
 *   0x47D664 (view)               the first view is drawn: places as drawn (pc_blend.h), then the packet to the draw thread
 *
 * On the CPU as before (job 201, its PC code), and counted by the reason in the log (kWhy): more than 32 colliders, more than
 * 2 planes; no slot left; a GPU without the compute pass; draw lists off (job 203 can only draw ours into a list); no view yet.
 * An emitter that is on the CPU when the reason is gone comes over with the particles it has: job 201 leaves them in the form a
 * new particle is sent in, so they go on from where they are. (Fire and smoke that never end would else stay there for ever.)
 *
 * The sprites' corners: two arrays the game keeps in the RSX's own memory, their addresses in the manager (+0x210; the part of
 * job 203's header that never changes). Read here in the first frame of the effects, before anything was drawn.
 *
 * Nothing in the game reads a single particle back: collisions with planes and bodies are the particles' own (in the shader),
 * sounds and lights hang on the script and the nodes.
 *
 *   PS3_PC_FXGPU        1 (default); 0 = no hooks, no GPU memory: everything as before
 *   PS3_PC_FXGPU_RATE   1 (default); 0 = every emitter in every frame
 *   PS3_PC_FXGPU_CHECK  1 = every packet is looked through for numbers that are none or out of bounds
 * Three "[fxgpu]" lines every 30 s: what ran, what was drawn, why emitters were left on the CPU.
 */
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/ps3_module.h"
#include "../../include/ps3emu/pc_stats.h"
#include "../video/pc_fx.h"
#include "../video/pc_fx_build.h"
#include "inf2_worldclock.h"
#include "pc_blend.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern uint8_t* vm_base;
extern unsigned char g_ppu_st_pmap[1u << 20];
void ppu_store_pm_recheck(uint32_t ea, uint32_t n);
void ppu_lean_st32(uint32_t ea, uint32_t v);
unsigned long long ps3_ms_now(void);
uint32_t cellGcmResolveLocated(int local, uint32_t offset);   /* video/cellGcmSys.c */
int job203_lists_on(void);                            /* native_jobs/job203.c */
int wws_nmod_enabled(int module);                     /* wws_njob.c */
int wws_nmod_mode(void);
float (*g_pc_fx_hand_hook)(float hand[3]);           /* rsx_guns_fx.inc: how much is drawn of what glows at the hand with the gun, and where that is */
void (*g_pc_fx_def_hook)(uint32_t def);               /* cheats.cpp: the lightning's colours, before an emitter's definition is read */

#define TOC       0x009DB730u
#define CLOCK     0x00A2C500u
#define MANAGER   0x00A7FA80u                         /* the effects' manager; + 0x90 = what job 201 gets of a frame (0x140 bytes) */
#define CORNERS   0x00A7FC90u                         /* (manager + 0x210) shape 0: the corners' RSX address, how many a sprite; shape 1 the same; + 0x14 main memory -> RSX */
#define BUDGET    0x00A7FD00u                         /* + 0 nodes stepped, + 4 the newest start, + 8 / + 0xC those to be dropped */
#define UPDATE    0x002C7068u
#define PER_S     1440
#define T_WORLD   48                                  /* ticks between two turns: 30 a second */
#define T_FAR     96                                  /* 15: what it hangs on is small on the screen */
#define T_HIDDEN  192                                 /* 7.5 */
#define COLLIDERS 32u
#define PLANES    2u

typedef uint32_t __attribute__((aligned(1), may_alias)) u32u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const u32u*)(vm_base + ea)); }
static inline uint32_t R16(uint32_t ea) { return (uint32_t)vm_base[ea] << 8 | vm_base[ea + 1u]; }
static inline uint8_t R8(uint32_t ea) { return *(volatile const uint8_t*)(vm_base + ea); }
static inline float asf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint32_t asu(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline float RF(uint32_t ea) { return asf(R32(ea)); }
static inline int pm_fast(uint32_t ea) { return __atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) == 1u; }
static inline void W32(uint32_t ea, uint32_t v)       /* the lift's own store (inf2_worldclock.c) */
{
    if (__builtin_expect(pm_fast(ea), 1)) {
        *(volatile u32u*)(vm_base + ea) = __builtin_bswap32(v);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(!pm_fast(ea), 0)) ppu_store_pm_recheck(ea, 4);
        return;
    }
    ppu_lean_st32(ea, v);
}
static inline void WF(uint32_t ea, float f) { W32(ea, asu(f)); }
/* one byte, by its word: both are the main thread's alone */
static inline void W8(uint32_t ea, uint8_t v) { const uint32_t s = 24u - 8u * (ea & 3u); W32(ea & ~3u, (R32(ea & ~3u) & ~(0xFFu << s)) | (uint32_t)v << s); }
static inline int gok(uint32_t ea) { return ea >= 0x10000u && ea < 0xF0000000u && !(ea & 3u); }
static inline void put32(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static inline void putf(uint8_t* p, float f) { put32(p, asu(f)); }

/* ---- calls into the game --------------------------------------------------------------------------------------------------- */
typedef void (*gfn)(ppu_context*);
enum { G_PLANES, G_MOTION, G_WORLD, G_N };
static const uint32_t kGame[G_N] = { 0x002BFE5Cu, 0x002C1B20u, 0x004AB55Cu };
static gfn s_game[G_N];
static ppu_hook_fn s_was_frame, s_was_step, s_was_update, s_was_idle, s_was_free, s_was_view;
static inline void go_on(ppu_hook_fn was, ppu_context* c, ppu_hook_body body) { if (was) was(c, body); else ppu_hook_call(c, body); }
/* 0x300 bytes of the guest's stack for what a call gives back; r1 is put back by unframe */
static uint32_t frame(ppu_context* c)
{
    const uint32_t sp = (uint32_t)c->gpr[1], at = (sp - 0x300u) & ~15u;
    W32(at, 0); W32(at + 4u, sp);
    c->gpr[1] = at;
    return at + 0x100u;
}
static int game_ready(void)                           /* looked up at the first emitter; one missing: they all stay on the CPU */
{
    static int is = -1;
    if (is < 0) {
        is = 1;
        for (int i = 0; i < G_N; i++)
            if (!(s_game[i] = (gfn)ps3_module_ppu_fn(kGame[i]))) { is = 0; fprintf(stderr, "[fxgpu] the game module has no function at 0x%08X: the particles stay on the CPU\n", kGame[i]); }
    }
    return is;
}
static void game(ppu_context* c, int which, uint32_t lr) { c->gpr[2] = TOC; c->lr = lr; ppu_hook_call(c, (ppu_hook_body)s_game[which]); }

typedef struct { float m[4][4]; } mat;                /* row vectors, the place in row 3, as the game keeps them */
static mat load_mat(uint32_t ea) { mat r; for (uint32_t k = 0; k < 16u; k++) r.m[k >> 2][k & 3u] = RF(ea + 4u * k); return r; }
static const mat kOne = { { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } } };

/* does this class keep its matrices in an array at +0xF8 (class numbers 5 .. 217)? One question per vtable */
static struct { uint32_t vt; int has; } s_class[256];
static int has_joints(ppu_context* c, uint32_t node)
{
    const uint32_t vt = R32(node), k = (vt >> 3) & 255u;
    if (!gok(vt)) return -1;
    if (s_class[k].vt == vt) return s_class[k].has;
    const uint32_t d = R32(vt + 0x10u), code = gok(d) ? R32(d) : 0;
    const gfn f = code ? (gfn)ps3_module_ppu_fn(code) : NULL;
    if (!f) return -1;
    c->gpr[3] = node; c->gpr[2] = R32(d + 4u); c->ctr = code; c->lr = 0x002C71C4u;
    ppu_hook_call(c, (ppu_hook_body)f);
    c->gpr[2] = TOC;
    const uint32_t id = gok((uint32_t)c->gpr[3]) ? R32((uint32_t)c->gpr[3] + 4u) : 0;
    s_class[k].has = (int32_t)id > 4 && (int32_t)id <= 0xD9;
    s_class[k].vt = vt;
    return s_class[k].has;
}
/* the matrix of the space an owner's particles are in. 0 = none to be had */
static int space_of(ppu_context* c, uint32_t owner, mat* m)
{
    const uint32_t parent = R32(owner + 0x180u);
    if (!parent) { *m = kOne; return 1; }
    if (!gok(parent)) return 0;
    const uint32_t sp0 = (uint32_t)c->gpr[1], at = frame(c);
    int ok = 0;
    const int j = has_joints(c, parent);
    if (j == 1) {
        const uint32_t ea = R32(parent + 0xF8u) + (R32(owner + 0x184u) + 1u) * 64u;
        if (gok(ea)) { *m = load_mat(ea); ok = 1; }
    } else if (j == 0) {
        c->gpr[3] = at; c->gpr[4] = parent;
        game(c, G_WORLD, 0x002C7AA8u);
        *m = load_mat(at); ok = 1;
    }
    c->gpr[1] = sp0;
    return ok;
}
static inline void to_rows(float lm[3][4], const mat* m) { for (int r = 0; r < 3; r++) for (int k = 0; k < 4; k++) lm[r][k] = m->m[k][r]; }
/* the inverse of the 3 x 3 part. 0 = there is none */
static int inverse3(const mat* m, double v[3][3])
{
#define A(i, k) ((double)m->m[i][k])
    const double c0 = A(1, 1) * A(2, 2) - A(1, 2) * A(2, 1), c1 = A(1, 2) * A(2, 0) - A(1, 0) * A(2, 2), c2 = A(1, 0) * A(2, 1) - A(1, 1) * A(2, 0);
    const double det = A(0, 0) * c0 + A(0, 1) * c1 + A(0, 2) * c2;
    if (!(fabs(det) > 1e-12 && fabs(det) < 1e30)) return 0;
    const double q = 1.0 / det;
    v[0][0] = c0 * q; v[0][1] = (A(0, 2) * A(2, 1) - A(0, 1) * A(2, 2)) * q; v[0][2] = (A(0, 1) * A(1, 2) - A(0, 2) * A(1, 1)) * q;
    v[1][0] = c1 * q; v[1][1] = (A(0, 0) * A(2, 2) - A(0, 2) * A(2, 0)) * q; v[1][2] = (A(0, 2) * A(1, 0) - A(0, 0) * A(1, 2)) * q;
    v[2][0] = c2 * q; v[2][1] = (A(0, 1) * A(2, 0) - A(0, 0) * A(2, 1)) * q; v[2][2] = (A(0, 0) * A(1, 1) - A(0, 1) * A(1, 0)) * q;
#undef A
    return 1;
}

/* ---- the buffers that have a slot ------------------------------------------------------------------------------------------- */
#define EM_HASH 2048u
typedef struct { uint32_t ea, number, node; int32_t rec; int16_t next; uint8_t used, visible; } slot_t;
static slot_t s_slot[PC_FX_SLOTS];
static int16_t s_em[EM_HASH];                         /* slot + 1 */
static uint32_t s_slots_used;
static inline uint32_t em_hash(uint32_t ea) { return (ea >> 4) * 2654435761u >> 21; }
static int slot_of(uint32_t e)
{
    for (int i = s_em[em_hash(e)] - 1; i >= 0; i = s_slot[i].next - 1) if (s_slot[i].ea == e) return s_slot[i].number == R32(e + 0x150u) ? i : -1;
    return -1;
}
static void slot_drop(int i)
{
    int16_t* at = &s_em[em_hash(s_slot[i].ea)];
    while (*at && *at - 1 != i) at = &s_slot[*at - 1].next;
    if (*at) *at = s_slot[i].next;
    s_slot[i].used = 0; s_slot[i].ea = 0;
    s_slots_used--;
    pc_fx_slot_free(i);
}
static void ea_drop(uint32_t e)                       /* whatever slot this address had */
{
    for (int i = s_em[em_hash(e)] - 1; i >= 0; i = s_slot[i].next - 1) if (s_slot[i].ea == e) { slot_drop(i); return; }
}
static int slot_make(uint32_t e, uint32_t node, int32_t rec)
{
    ea_drop(e);
    const int i = pc_fx_slot_new();
    if (i < 0) return -1;
    const uint32_t h = em_hash(e);
    s_slot[i] = (slot_t){ e, R32(e + 0x150u), node, rec, s_em[h], 1, 1 };
    s_em[h] = (int16_t)(i + 1);
    s_slots_used++;
    return i;
}

/* ---- the nodes -------------------------------------------------------------------------------------------------------------- */
#define RECS 4096u
typedef struct {
    uint32_t node, def, start, owner;                 /* whose it is; node 0 = free */
    int32_t last, until;                              /* its last turn; the tick its births reach to (pc_fx_births) */
    int32_t took;                                     /* its last step: the game itself gives some owners a turn only every 144 ticks */
    int32_t one_end;                                  /* watch_one: when its last particle dies */
    uint32_t flags, seen;                             /* as asked for last; the frame it was asked for */
    int32_t next;
    uint8_t hold, out1, out2;                         /* it may be left out between its turns, and what it answered */
    uint8_t slots, visible, was_visible;              /* has slots (this frame's sweep); in view now, in its last turn */
    uint8_t why; uint32_t again;                      /* the GPU could not take it: the reason, and the frame to ask again */
} rec_t;
static rec_t s_rec[RECS + 1u];                        /* 1 .. RECS */
static int32_t s_node[RECS], s_rec_free;
static inline uint32_t node_hash(uint32_t n) { return (n >> 4) * 2654435761u >> 20; }
static int32_t rec_find(uint32_t node)
{
    for (int32_t i = s_node[node_hash(node)]; i; i = s_rec[i].next) if (s_rec[i].node == node) return i;
    return 0;
}
static void rec_drop(int32_t i)
{
    int32_t* at = &s_node[node_hash(s_rec[i].node)];
    while (*at && *at != i) at = &s_rec[*at].next;
    if (*at) *at = s_rec[i].next;
    s_rec[i].node = 0; s_rec[i].next = s_rec_free; s_rec_free = i;
}
static int32_t rec_make(uint32_t node)
{
    const int32_t i = s_rec_free;
    if (!i) return 0;
    s_rec_free = s_rec[i].next;
    const uint32_t h = node_hash(node);
    memset(&s_rec[i], 0, sizeof s_rec[i]);
    s_rec[i].node = node; s_rec[i].next = s_node[h]; s_node[h] = i;
    return i;
}

static int s_rate = 1;
static uint32_t s_frame;                              /* frames of the effects */
static int32_t s_now, s_step = 24;                    /* the clock's ticks in this frame, and how many a frame has */
static uint64_t s_stamp;
static int s_published = 1;
static struct { uint32_t node; int32_t rec, step, next; } s_cur;   /* the node whose step runs */
static struct { uint64_t held, stepped, gpu, cpu, empty, declined, no_slot, births_dropped, places, swept, idle_births; } s_c;

/* why an emitter's update stayed on the CPU: the first thing in the way */
enum { Y_NONE, Y_MEMORY, Y_PASS, Y_CORNERS0, Y_CORNERS1, Y_VIEW, Y_REFUSED, Y_GAME, Y_JOBS, Y_203, Y_LISTS, Y_COLLIDERS, Y_OLD, Y_ROOM, Y_SLOT, Y_SPACE,
       Y_PLANES, Y_BUILD, Y_LINKS, Y_N };
static const char* const kWhy[Y_N] = { "", "no memory", "compute pass not ready", "corners of shape 0 unknown", "corners of shape 1 unknown", "no view yet",
    "a draw list was refused", "game functions missing", "PC jobs off", "PC job 203 off", "draw lists off", "over 32 colliders", "its particles not readable",
    "waiting for room in a packet", "no slot", "no matrix", "over 2 planes", "parameters not usable", "its lists not readable" };
static uint64_t s_why[Y_N];

static int why_not(uint32_t shape)
{
    switch (pc_fx_why(shape)) {
    case PC_FX_YES:       break;
    case PC_FX_NO_MEMORY: return Y_MEMORY;
    case PC_FX_NO_PASS:   return Y_PASS;
    case PC_FX_NO_VIEW:   return Y_VIEW;
    case PC_FX_NO_LISTS:  return Y_REFUSED;
    default:              return shape ? Y_CORNERS1 : Y_CORNERS0;
    }
    return !game_ready() ? Y_GAME : wws_nmod_mode() != 1 ? Y_JOBS : !wws_nmod_enabled(203) ? Y_203 : !job203_lists_on() ? Y_LISTS : Y_NONE;
}

/* the corners of the two sprite shapes, again if the game moves them */
static struct { uint32_t array, per; int ok; } s_shape[2];
static void learn_corners(void)
{
    for (uint32_t k = 0; k < 2u; k++) {
        const uint32_t array = R32(CORNERS + 8u * k), per = R32(CORNERS + 8u * k + 4u);
        if (s_shape[k].ok && s_shape[k].array == array && s_shape[k].per == per) continue;
        s_shape[k].array = array; s_shape[k].per = per;
        if (!array || !per || per > FXG_MAX_PER) continue;
        /* bit 31: main memory. Clear: the RSX's own, as the draw engine finds an array at location 0 */
        const uint32_t ea = array & 0x80000000u ? (array - R32(CORNERS + 0x14u)) & 0x7FFFFFFFu : cellGcmResolveLocated(1, array);
        if (!gok(ea) || ea + 16u * per > 0xF0000000u) continue;
        float c[4u * FXG_MAX_PER];
        for (uint32_t q = 0; q < 4u * per; q++) c[q] = RF(ea + 4u * q);
        if (!pc_fx_corners(k, c, per)) continue;
        s_shape[k].ok = 1;
        fprintf(stderr, "[fxgpu] sprite shape %u: %u corners at 0x%08X (%s memory), the first (%g %g %g %g)\n", k, per, ea, array & 0x80000000u ? "main" : "RSX", c[0], c[1], c[2], c[3]);
    }
}

/* ---- a node's update, the PC way ---------------------------------------------------------------------------------------------- */
static inline uint32_t alive(uint32_t e) { return R32(e + 0xD0u) + R16(e + 0xD4u) + R16(e + 0xD6u); }
static uint32_t noise32(void) { static uint32_t x = 0x9E3779B9u; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; }

#define BUFFERS 64
enum { W_BODY, W_NONE, W_LIVE };                      /* the game's own function must run; nothing left alive; done here */
static int on_cpu(int why) { s_c.cpu++; s_why[why]++; return W_BODY; }
/* the GPU cannot take it, and the reason lies in the emitter: not asked in every frame, asking costs calls into the game */
static int declined(int32_t rec, int why)
{
    if (rec) { s_rec[rec].why = (uint8_t)why; s_rec[rec].again = s_frame + 64u; }
    s_c.declined++; s_why[why]++;
    return W_BODY;
}
/* the particles a buffer has on the CPU: job 201's output, which the game hands to its next job just so. 0 = none; -1 = not to be read */
static int32_t cpu_particles(uint32_t e, uint32_t* at)
{
    const uint32_t n = R32(e + 0xD0u);
    if (!n) return 0;
    *at = R32(e + 0x12Cu);
    return n <= FXG_SLOT && gok(*at) && *at + 32u * n <= 0xF0000000u ? (int32_t)n : -1;
}
/* (guns) what hangs on the hand that holds a gun, or was last seen in it, is drawn weaker: the alpha of its colour keys (def + 0x144: four rows of
 * four, 8 bytes apart), in our copy only */
static void at_the_gun(uint8_t* S, uint32_t def, uint32_t owner, uint32_t e, const mat* P)
{
    float hand[3], at[3];
    const float left = g_pc_fx_hand_hook(hand);
    if (!(left < 1.0f) || R32(def) != 0x3B7u) return;
    if (R32(owner + 0x180u)) for (int k = 0; k < 3; k++) at[k] = P->m[3][k];
    else for (uint32_t k = 0; k < 3u; k++) {
        const float lo = RF(e + 4u * k), hi = RF(e + 0xCu + 4u * k);
        if (!(hi - lo < 120.0f)) return;
        at[k] = 0.5f * (lo + hi);
    }
    const float d2 = (at[0] - hand[0]) * (at[0] - hand[0]) + (at[1] - hand[1]) * (at[1] - hand[1]) + (at[2] - hand[2]) * (at[2] - hand[2]);
    if (!(d2 < 32.0f * 32.0f)) return;
    for (uint32_t i = 0; i < 16u; i++) { uint8_t* a = S + 0x1E0 + 0x14 + 0x20 * (i >> 2) + 8 * (i & 3u) + 3; *a = (uint8_t)((float)*a * left + 0.5f); }
    static uint32_t seen[16]; static int n, log = -1;
    if (log < 0) { const char* q = getenv("PS3_PC_GUNS_LOG"); log = q && atoi(q); }
    int k = 0; while (k < n && seen[k] != def) k++;
    if (log && k == n && n < 16) { seen[n++] = def; fprintf(stderr, "[guns] the game's glow at the gun hand drawn at %.2f: effect %08X, %.0f cm from it, %s, colours %08X %08X\n", left, def, sqrtf(d2), R32(owner + 0x180u) ? "hangs on it" : "loose", R32(def + 0x144u), R32(def + 0x184u)); }
}
/* (first person) the glow the game hangs on its own hands: 0 .. 1 of it is left (pc_fp.c). Where it is born, else the middle of what lives of it */
float pc_fp_glow(const float at[3], uint32_t def, int hangs);
extern volatile int g_pc_fp_body;
static void at_his_hands(uint8_t* S, uint32_t def, uint32_t owner, uint32_t e, const mat* P)
{
    float at[3]; const uint32_t blk = R32(e + 0x134u); const int hangs = R32(owner + 0x180u) != 0;
    if (gok(blk) && R8(blk + 0xF8u)) for (uint32_t k = 0; k < 3u; k++) at[k] = RF(blk + 0x30u + 4u * k);
    else if (hangs) for (int k = 0; k < 3; k++) at[k] = P->m[3][k];
    else for (uint32_t k = 0; k < 3u; k++) at[k] = 0.5f * (RF(e + 4u * k) + RF(e + 0xCu + 4u * k));
    const float left = pc_fp_glow(at, def, hangs); if (!(left < 1.0f)) return;
    for (uint32_t i = 0; i < 16u; i++) { uint8_t* a = S + 0x1E0 + 0x14 + 0x20 * (i >> 2) + 8 * (i & 3u) + 3; *a = (uint8_t)((float)*a * left + 0.5f); }
}
/* PS3_PC_FXGPU_LOG=1: every kind of emitter once a place, with its script, its rate and its particles' life; =<id, hex>: each turn of the kind at
 * that address (its def) */
static uint32_t s_log;
static int s_even = 1;                                /* PS3_PC_FXGPU_EVEN=0: births as v0.7.0 had them, up to a turn late */
static void log_emitter(uint32_t node, uint32_t def, uint32_t owner, uint32_t e, int32_t step, int32_t next, int32_t until)
{
    const uint32_t blk = R32(e + 0x134u), id = R32(def), n = R16(e + 0xD4u);
    if (s_log != 1u) {
        if (def != s_log) return;
        fprintf(stderr, "[fxlog] %08X node %08X now %d step %d next %d until %+d births %u first %+.1f every %.1f alive %u frac %.3f\n", id, node, s_now, step, next, until - s_now, n,
                gok(blk) ? RF(blk + 0xE0u) * 1440.0f : 0.0f, gok(blk) ? RF(blk + 0xE4u) * 1440.0f : 0.0f, R32(e + 0xD0u), RF(node + 0x44u));
        return;
    }
    if (!gok(blk)) return;
    static uint32_t seen[4096]; static uint32_t lines;
    const uint32_t key = (def * 2654435761u) ^ ((uint32_t)(int32_t)(RF(blk + 0x30u) / 400.0f) * 73856093u) ^ ((uint32_t)(int32_t)(RF(blk + 0x34u) / 400.0f) * 19349663u);
    uint32_t h = key >> 20;
    for (int k = 0; k < 8 && seen[h]; k++, h = (h + 1u) & 4095u) if (seen[h] == key) return;
    if (seen[h] || lines >= 3000u) return;
    seen[h] = key; lines++;
    char t[400]; int at = 0;
    const uint32_t st = R32(def + 0xB0u), ns = R32(def + 0xB4u);
    t[0] = 0;
    for (uint32_t i = 0; i < ns && i < 8u && gok(st) && at < 320; i++)
        at += snprintf(t + at, sizeof t - (size_t)at, " %u(%.4g %.4g %.4g)", R32(st + 20u * i), RF(st + 20u * i + 4u), RF(st + 20u * i + 8u), RF(st + 20u * i + 12u));
    fprintf(stderr, "[fxlog] id %08X def %08X life %.4g..%.4g rate %.4g x life %.3g, births %u first %.4g every %.4g, size %.4g..%.4g, loop %u, at %.0f %.0f %.0f parent %08X own space %u, step %d next %d; script%s\n",
            id, def, RF(def + 0x6Cu), RF(def + 0x70u), RF(node + 0x48u), RF(node + 0x48u) * RF(def + 0x70u), n, RF(blk + 0xE0u), RF(blk + 0xE4u), RF(def + 0x74u), RF(def + 0x78u),
            R8(node + 0x55u), RF(blk + 0x30u), RF(blk + 0x34u), RF(blk + 0x38u), R32(owner + 0x180u), !vm_base[blk + 0xF8u], step, next, t);
}
/* PS3_PC_FXGPU_WATCH=1 (tools/fault_checks.py): the effects that show one particle at a time (a mission's sign: the next is born
 * as the last one dies). How much of the time did they show none, or two? Said every 5 seconds; should be near 0 for each */
static int s_watch;
typedef struct one_def { uint32_t def; float x, y, z, life; double time, none, two; uint32_t births, unseen; } one_def;
static one_def s_one[64];
static int32_t s_one_said;
static void watch_one(uint32_t node, uint32_t def, uint32_t e, int32_t rec, const pc_fx_src* q)
{
    const uint32_t blk = R32(e + 0x134u), n = R16(e + 0xD4u);
    const float life = RF(def + 0x70u) * 1440.0f, many = RF(node + 0x48u) * RF(def + 0x70u);
    if (rec <= 0 || !n || !gok(blk) || !(many > 0.97f && many < 1.03f) || !(RF(def + 0x6Cu) > 0.97f * RF(def + 0x70u))) return;
    const float first = RF(blk + 0xE0u) * 1440.0f, every = RF(blk + 0xE4u) * 1440.0f;
    if (!(every < 0.0f)) return;
    one_def* o = NULL;
    for (int i = 0; i < 64 && !o; i++) if (s_one[i].def == def || !s_one[i].def) o = &s_one[i];
    if (!o) return;
    if (!o->def) { o->def = def; o->x = RF(blk + 0x30u); o->y = RF(blk + 0x34u); o->z = RF(blk + 0x38u); o->life = life; }
    int32_t end = s_rec[rec].one_end;
    for (uint32_t i = n < 64u ? n : 64u; i-- > 0;) {                 /* (the game's first is the youngest) */
        const float at = pc_fx_birth(q, first + (float)i * every);
        const int32_t b = s_now + (int32_t)(at < 0.0f ? at - 0.5f : at + 0.5f), seen = b > s_now ? b : s_now, gap = seen - end;
        const int32_t over = b + (int32_t)(life + 0.5f);
        if (over <= seen) { o->unseen++; continue; }                 /* gone before a picture had it */
        if (end && gap > -720 && gap < 720) { o->time += over - end; if (gap > 0) o->none += gap; else o->two -= gap; o->births++; }
        end = over ? over : 1;
    }
    s_rec[rec].one_end = end;
    if (s_now - s_one_said > 5 * 1440 || s_now < s_one_said) {
        s_one_said = s_now;
        for (int i = 0; i < 64 && s_one[i].def; i++) if (s_one[i].births + s_one[i].unseen)
            fprintf(stderr, "[fxone] def %08X at %.0f %.0f %.0f, one at a time for %.3f s: %u births, %u never seen, none %.1f %%, two %.1f %% of the time\n",
                    s_one[i].def, s_one[i].x, s_one[i].y, s_one[i].z, s_one[i].life / 1440.0f, s_one[i].births + s_one[i].unseen, s_one[i].unseen,
                    s_one[i].time > 0.0 ? 100.0 * s_one[i].none / s_one[i].time : 100.0, s_one[i].time > 0.0 ? 100.0 * s_one[i].two / s_one[i].time : 0.0);
    }
}
static int node_update(ppu_context* c, uint32_t node, int32_t rec, int32_t step, int32_t next)
{
    /* whose is it? */
    uint32_t list[BUFFERS]; int slot[BUFFERS], n = 0, ours = 0, theirs = 0;
    for (uint32_t e = R32(node + 0x60u); e && n < BUFFERS; e = R32(e + 0x120u)) {
        if (!gok(e)) return on_cpu(Y_LINKS);
        if (!alive(e)) continue;
        list[n] = e; slot[n] = slot_of(e);
        ours += slot[n] >= 0; theirs += slot[n] < 0 && R32(e + 0xD0u) != 0;
        n++;
    }
    if (!n) { s_c.empty++; return W_BODY; }           /* (it gives the empty buffers back) */
    const uint32_t def = R32(node + 0x14u), owner = R32(node + 0x34u);
    if (!gok(def) || !gok(owner)) return on_cpu(Y_LINKS);
    const uint32_t shape = R8(def + 0x249u) != 0, ncol = R32(node + 0x70u);
    if (!ours) {
        if (rec && s_rec[rec].why && (int32_t)(s_frame - s_rec[rec].again) < 0) return on_cpu(s_rec[rec].why);
        if (rec) s_rec[rec].why = 0;
        int why = why_not(shape);
        if (!why && ncol > COLLIDERS) why = Y_COLLIDERS;
        if (!why && pc_fx_slots_free() < (uint32_t)n) why = Y_SLOT;
        if (!why && theirs) {                         /* it comes over with what lives of it, all or nothing */
            uint32_t sum = 0;
            for (int i = 0; i < n && !why; i++) {
                uint32_t from;
                const int32_t had = cpu_particles(list[i], &from);
                const uint32_t all = (had > 0 ? (uint32_t)had : 0u) + R16(list[i] + 0xD4u) + R16(list[i] + 0xD6u);
                if (had < 0 || all > FXG_SLOT) why = Y_OLD;
                sum += all;
            }
            if (!why && sum + PC_FX_WORDS / FXG_BIRTH_WORDS / 2u > pc_fx_room()) why = Y_ROOM;   /* (half of a packet is for the births) */
        }
        if (why) return on_cpu(why);
    }

    if (g_pc_fx_def_hook) g_pc_fx_def_hook(def);
    static uint8_t S[0x400] __attribute__((aligned(16)));
    memcpy(S, vm_base + MANAGER + 0x90u, 0x140);
    memcpy(S + 0x140, vm_base + def + 0x10u, 0xA0);
    memcpy(S + 0x1E0, vm_base + def + 0x130u, 0x100);

    const uint32_t sp0 = (uint32_t)c->gpr[1], at = frame(c);
    mat P;
    int ok = space_of(c, owner, &P), flat = 0;
    float lm[3][4];
    to_rows(lm, &P);
    double inv[3][3];
    ok = ok && inverse3(&P, inv);
    if (ok && __builtin_expect(g_pc_fx_hand_hook != 0, 0)) at_the_gun(S, def, owner, list[0], &P);
    if (ok && __builtin_expect(g_pc_fp_body, 0)) at_his_hands(S, def, owner, list[0], &P);
    /* the planes it falls on */
    uint32_t npl = 0;
    uint8_t planes[16 * PLANES];
    memset(planes, 0, sizeof planes);
    if (ok && R8(def + 0x262u)) {
        W32(at, 0);
        c->gpr[3] = owner; c->gpr[4] = at; c->gpr[5] = at + 0x10u;
        game(c, G_PLANES, 0x002C7B1Cu);
        npl = R32(at);
        if (npl > PLANES) { ok = 0; flat = 1; } else memcpy(planes, vm_base + at + 0x10u, 16u * npl);
    }
    /* how its owner moves */
    mat D; memset(&D, 0, sizeof D);
    if (ok && ((R32(def + 0x21Cu) | R32(def + 0x220u) | R32(def + 0x224u) | R32(def + 0x228u)) & 0x7FFFFFFFu)) {
        c->gpr[3] = owner; c->gpr[4] = 0; c->gpr[5] = at; c->gpr[6] = 0; c->gpr[7] = 0;
        game(c, G_MOTION, 0x002C7884u);
        D = load_mat(at);
    }
    c->gpr[1] = sp0;
    /* what it may bump into */
    static uint8_t coll[64 * COLLIDERS];
    uint32_t nc = 0;
    if (ok && ncol && ncol <= COLLIDERS) {
        const uint32_t a = R32(node + 0x6Cu);
        for (uint32_t k = 0; gok(a) && k < ncol; k++) {
            const uint32_t o = R32(a + 4u * k);
            if (!gok(o) || !gok(R32(o + 0x14u))) continue;
            const mat W = load_mat(o + 0xB0u), B = load_mat(R32(o + 0x14u) + 0x90u);
            for (int i = 0; i < 4; i++)
                for (int q = 0; q < 4; q++)
                    putf(coll + 64u * nc + 16 * i + 4 * q, B.m[i][0] * W.m[0][q] + B.m[i][1] * W.m[1][q] + B.m[i][2] * W.m[2][q] + B.m[i][3] * W.m[3][q]);
            nc++;
        }
    }
    if (!ok && !ours) return declined(rec, flat ? Y_PLANES : Y_SPACE);

    float motion[8];
    {
        const float a[3] = { RF(def + 0xB8u), RF(def + 0xBCu), RF(def + 0xC0u) };
        const uint32_t in = R32(def + 0xECu);
        for (int k = 0; k < 3; k++) motion[k] = in == 0 ? a[k] : in == 1 && ok ? (float)(a[0] * inv[0][k] + a[1] * inv[1][k] + a[2] * inv[2][k]) : 0.0f;
        motion[3] = RF(def + 0xDCu);
        for (uint32_t k = 0; k < 4u; k++) motion[4u + k] = k < 3u ? RF(def + 0xC4u + 4u * k) : RF(def + 0xE0u);
    }
    uint8_t* const E = S + 0x2E0;                     /* the buffer as the job would have it */
    pc_fx_src in;
    memset(&in, 0, sizeof in);
    in.S = S; in.coll = coll; in.motion = motion;
    in.dt = (float)(step > 0 ? step : 1) * (1.0f / (float)PER_S);
    if (rec) {
        /* two long steps one after the other: the next will be as long, whatever was planned */
        const int32_t was = s_rec[rec].took, both = was < step ? was : step;
        s_rec[rec].took = step;
        pc_fx_births(&in, &s_rec[rec].until, s_now, step, s_even && both > next ? both : next, s_step);
    }
    if (__builtin_expect(!s_even, 0) && rec) { int32_t l = next - (int32_t)in.birth_at; if (l < step / 4 + 1) l = step / 4 + 1; in.birth_scale = (float)l / (float)(step > 0 ? step : 1); in.birth_step = 0.0f; s_rec[rec].until = s_now + (int32_t)in.birth_at + l; }
    if (__builtin_expect(s_log != 0, 0)) for (int i = 0; i < n; i++) log_emitter(node, def, owner, list[i], step, next, rec ? s_rec[rec].until : s_now);
    if (__builtin_expect(s_watch, 0)) watch_one(node, def, list[0], rec, &in);
    const uint32_t mesh = R32(def + 0xD0u);
    if (gok(mesh) && R16(def + 0x9Cu) && gok(R32(mesh)) && gok(R32(mesh + 8u))) { in.pts = vm_base + R32(mesh); in.tri = vm_base + R32(mesh + 8u); }

    int took = 0;
    for (int i = 0; i < n && ok; i++) {
        const uint32_t e = list[i], blk = R32(e + 0x134u), wind = R32(node + 0x68u);
        const int fresh = slot[i] < 0;
        if (fresh && (slot[i] = slot_make(e, node, rec)) < 0) { s_c.no_slot++; continue; }
        s_slot[slot[i]].rec = rec;
        memcpy(E, vm_base + e, 0x120);
        put32(E + 0x18, noise32() & 0x3FFFFFFFu);
        for (int r = 0; r < 3; r++) for (int k = 0; k < 4; k++) { putf(E + 0x20 + 16 * r + 4 * k, lm[r][k]); putf(E + 0x80 + 16 * r + 4 * k, D.m[k][r]); }
        if (gok(wind)) memcpy(E + 0xB0, vm_base + wind + 0x110u, 24); else memset(E + 0xB0, 0, 24);
        E[0xDA] = wind != 0;
        put32(E + 0xC8, 0x49742400u); put32(E + 0xCC, 0x49742400u);   /* 0x749EB0 + 0x20: no fade by distance */
        memcpy(E + 0xE0, planes, sizeof planes);
        E[0x100] = (uint8_t)npl; E[0x101] = (uint8_t)nc; E[0x102] = E[0x103] = 1;
        in.blk = gok(blk) ? vm_base + blk : NULL;
        /* the chain of trail pieces, in a row */
        static uint8_t trail[48 * 1366];
        uint32_t nt = 0;
        const uint32_t want = R16(e + 0xD8u) / 48u;
        for (uint32_t t = R32(e + 0x130u); gok(t) && nt < want; t = R32(t + 0x2Cu)) memcpy(trail + 48u * nt++, vm_base + t, 48);
        in.trail = nt ? trail : NULL; in.trail_bytes = 48u * nt;
        uint32_t from = 0;
        const int32_t had = fresh ? cpu_particles(e, &from) : 0;
        in.old = had > 0 ? vm_base + from : NULL; in.n_old = had > 0 ? (uint32_t)had : 0u;
        in.old_at = s_now - (step > 0 ? step : 1);    /* where its last turn, on the CPU, has left them */
        if (fresh) {                                  /* its positions are counted from where the first ones are born */
            in.org[0] = in.org[1] = in.org[2] = 0;
            if (in.blk && R8(blk + 0xF8u)) {          /* (0 = born in the owner's own space, about its zero) */
                double w[3];
                for (uint32_t k = 0; k < 3u; k++) w[k] = (double)RF(blk + 0x30u + 4u * k) - (double)P.m[3][k];
                for (int k = 0; k < 3; k++) in.org[k] = w[0] * inv[0][k] + w[1] * inv[1][k] + w[2] * inv[2][k];
            } else if (!in.blk && nt) for (uint32_t k = 0; k < 3u; k++) in.org[k] = RF(R32(e + 0x130u) + 4u * k);
            else if (!in.blk && in.old) for (uint32_t k = 0; k < 3u; k++) in.org[k] = RF(from + 4u * k);
        }
        if (pc_fx_update(slot[i], &in, shape) >= 0) { took++; continue; }
        if (!fresh) continue;                         /* (its last parameters stay) */
        slot_drop(slot[i]); slot[i] = -1;
    }
    if (!took && !ours) {                             /* nothing of it is on the GPU: the CPU has it, untouched so far */
        return declined(rec, Y_BUILD);
    }
    /* what the game reads of them */
    int living = 0;
    for (int i = 0; i < n; i++) {
        const uint32_t e = list[i];
        if (slot[i] < 0) s_c.births_dropped += R16(e + 0xD4u) + R16(e + 0xD6u);
        W32(e + 0xD4u, 0); W32(e + 0xD8u, R32(e + 0xD8u) & 0xFFFFu);
        W32(e + 0x12Cu, 0); W32(e + 0x130u, 0); W32(e + 0x134u, 0);
        W8(e + 0x138u, 0xFF);
        if (slot[i] < 0) { W32(e + 0xD0u, 0); W32(e + 0x104u, 0); W32(e + 0x108u, 0); continue; }
        pc_fx_view v;
        pc_fx_look(slot[i], &v);
        s_slot[slot[i]].visible = v.visible != 0;
        if (v.live) living = 1;
        W32(e + 0xD0u, v.live);
        W32(e + 0x104u, PC_FX_WHOLE); W32(e + 0x108u, pc_fx_handle(slot[i]));
        for (uint32_t k = 0; k < 3u; k++) { WF(e + 4u * k, v.lo[k]); WF(e + 0xCu + 4u * k, v.hi[k]); }
        WF(e + 0x10Cu, v.near2); WF(e + 0x110u, v.far2);
    }
    s_c.gpu++;
    return living ? W_LIVE : W_NONE;
}

/* ---- hooks --------------------------------------------------------------------------------------------------------------------- */
static void hook_update(ppu_context* c, ppu_hook_body body)
{
    const uint32_t node = (uint32_t)c->gpr[3];
    if (c->thread_id != 1 || !gok(node)) { go_on(s_was_update, c, body); return; }
    const int in_step = s_cur.node == node;
    const uint64_t empty = s_c.empty, lr = c->lr;
    const int did = node_update(c, node, in_step ? s_cur.rec : 0, in_step ? s_cur.step : s_step, in_step ? s_cur.next : s_step);
    c->lr = lr;                                       /* (the game calls in there set it) */
    if (in_step && s_cur.rec) s_rec[s_cur.rec].hold = did != W_BODY || (s_c.empty != empty && pc_fx_gpu_ready());
    if (did == W_BODY) { c->gpr[3] = node; go_on(s_was_update, c, body); return; }
    c->gpr[3] = did == W_LIVE;
}

static inline int is_particles(uint32_t node)
{
    const uint32_t vt = R32(node), d = gok(vt) ? R32(vt + 0x30u) : 0;
    return gok(d) && R32(d) == UPDATE;
}
/* somebody gave it new particles since (0x2C5D20, a trail's parent): their memory is this frame's */
static int waiting(uint32_t node)
{
    int n = 0;
    for (uint32_t e = R32(node + 0x60u); gok(e) && n < BUFFERS; e = R32(e + 0x120u), n++)
        if (R32(e + 0xD4u) || R32(e + 0x130u)) return 1;
    return 0;
}
/* every how many ticks it has its turn; *k = the object on the world clock it goes with, or 0 */
static int32_t period_of(uint32_t node, uint32_t owner, const rec_t* r, uint32_t* k)
{
    *k = 0;
    if (!s_rate || !wc_on() || R32(node + 0x30u)) return 0;
    uint32_t parent = R32(owner + 0x180u);
    if (!parent) parent = R32(owner + 0x178u);
    int tier = WC_WORLD;
    if (gok(parent)) {
        const uint32_t q = pcb_clock(parent);
        if (wc_serial(q)) { *k = q; tier = wc_tier(q); }
    }
    if (tier == WC_EVERY_FRAME) return 0;
    return !(r && r->slots ? r->visible : tier != WC_HIDDEN) ? T_HIDDEN : tier == WC_FAR ? T_FAR : T_WORLD;
}
static void hook_step(ppu_context* c, ppu_hook_body body)
{
    const uint32_t node = (uint32_t)c->gpr[3], flags = (uint32_t)c->gpr[4], o1 = (uint32_t)c->gpr[5], o2 = (uint32_t)c->gpr[6];
    if (c->thread_id != 1 || !gok(node) || !is_particles(node) || !gok(R32(node + 0x34u)) || !gok(R32(node + 0x14u))) { go_on(s_was_step, c, body); return; }
    const uint32_t def = R32(node + 0x14u), owner = R32(node + 0x34u), start = R32(node + 0x3Cu);
    const int32_t now = (int32_t)R32(CLOCK + 4u);
    int32_t i = rec_find(node);
    if (i && (s_rec[i].def != def || s_rec[i].start != start || s_rec[i].owner != owner)) { rec_drop(i); i = 0; }
    rec_t* r = i ? &s_rec[i] : NULL;
    uint32_t k;
    const int32_t period = period_of(node, owner, r, &k), el = r ? now - r->last : 0;
    if (r) r->seen = s_frame;
    if (r && r->hold && period && el > 0 && el < 2 * T_HIDDEN && flags == r->flags && (r->out1 | r->out2) && !(r->visible && !r->was_visible)) {
        const uint32_t kind = R32(def + 0xFCu);
        const int early = el + s_step / 2 < period || (k && el < 2 * period && !wc_peek(k));
        const int dropped = (int32_t)R32(BUDGET + 8u) >= (int32_t)start;                        /* too many effects: the oldest go */
        if (early && !dropped && !((kind == 3u || kind == 4u) && R8(owner + 0x1B2u)) && !waiting(node)) {
            W32(BUDGET, R32(BUDGET) + 1u);
            if ((int32_t)start > (int32_t)R32(BUDGET + 4u)) W32(BUDGET + 4u, start);
            W8(o1, r->out1); W8(o2, r->out2);
            s_c.held++;
            return;
        }
    }
    s_c.stepped++;
    if (!i) i = rec_make(node);
    const int32_t step = r && el > 0 && el <= PER_S / 4 ? el : r && el > PER_S / 4 ? PER_S / 4 : s_step;
    if (i) { r = &s_rec[i]; r->def = def; r->start = start; r->owner = owner; r->flags = flags; r->seen = s_frame; r->hold = 0; }
    int32_t next = s_step;
    if (period > next) next = (period - s_step / 2 + s_step - 1) / s_step * s_step;             /* whole frames */
    s_cur.node = node; s_cur.rec = i; s_cur.step = step; s_cur.next = next;
    const int own = step > s_step + s_step / 2;
    if (own) wc_enter((float)step * (1.0f / (float)PER_S));
    go_on(s_was_step, c, body);
    if (own) wc_leave();
    s_cur.node = 0;
    if (!i) return;
    r->last = now; r->out1 = R8(o1); r->out2 = R8(o2); r->was_visible = r->visible;
    if (!(r->out1 | r->out2) && (flags & 2u)) rec_drop(i);                                       /* it was the last of it */
}

static void hook_idle(ppu_context* c, ppu_hook_body body)
{
    const uint32_t node = (uint32_t)c->gpr[3];
    int ours = 0, any = 0;
    if (c->thread_id == 1 && s_slots_used && gok(node)) {
        int n = 0;
        for (uint32_t e = R32(node + 0x60u); gok(e) && n < BUFFERS; e = R32(e + 0x120u), n++) { ours |= slot_of(e) >= 0; any |= alive(e) != 0; }
    }
    if (!ours || !any) { go_on(s_was_idle, c, body); return; }
    if (waiting(node)) { s_c.idle_births++; node_update(c, node, rec_find(node), 1, s_step); }
}
static void hook_free(ppu_context* c, ppu_hook_body body)
{
    if (c->thread_id == 1 && s_slots_used) ea_drop((uint32_t)c->gpr[3]);
    go_on(s_was_free, c, body);
}

static void report(void)
{
    static unsigned long long next;
    const unsigned long long t = ps3_ms_now();
    if (!next) { next = t + 30000ull; return; }
    if (t < next) return;
    next = t + 30000ull;
    static pc_fx_stats l; static uint64_t lc[11];
    pc_fx_stats s; uint64_t n[11];
    pc_fx_stats_get(&s);
    memcpy(n, &s_c, sizeof n);
    _Static_assert(sizeof n == sizeof s_c, "the counters");
#define D(x) (unsigned long long)(s.x - l.x)
#define E(i) (unsigned long long)(n[i] - lc[i])
    fprintf(stderr, "[fxgpu] 30s: nodes held %llu, stepped %llu (GPU %llu, CPU %llu, empty %llu, declined %llu); %u emitters now; packets %llu (kept back %llu), "
            "emitters in them %llu (%llu out of view), births %llu (%llu of them extra, lost %llu); results %llu (lost %llu); no slot %llu, crowded %llu, births dropped %llu, places %llu, swept %llu, "
            "born while the world stood %llu; draws too late %llu\n",
            E(0), E(1), E(2), E(3), E(4), E(5), s_slots_used, D(packets), D(kept_back), D(emitters), D(hidden), D(births), D(births_more), D(births_lost), D(results), D(results_lost),
            E(6), D(crowded), E(7), E(8), E(9), E(10), D(stale));
    fprintf(stderr, "[fxgpu] 30s: came over from the CPU %llu emitters with %llu particles; packets run %llu (lost %llu), draws %llu (not of the last packet %llu), "
            "asked for with no packet of theirs yet %llu (few: a frame that needed none; about as many as emitters drawn: job 203 runs too early)\n", D(taken), D(taken_particles), D(note[PC_FX_RAN]), D(note[PC_FX_LOST]), D(note[PC_FX_DREW]), D(note[PC_FX_MISSED]), D(note[PC_FX_EARLY]));
    {
        static uint64_t lw[Y_N];
        char t[1024]; int at = 0;
        for (int k = 1; k < Y_N && at < (int)sizeof t - 64; k++) { at += snprintf(t + at, sizeof t - (size_t)at, "%s%s %llu", k > 1 ? ", " : "", kWhy[k], (unsigned long long)(s_why[k] - lw[k])); lw[k] = s_why[k]; }
        fprintf(stderr, "[fxgpu] 30s: updates left on the CPU, why: %s\n", t);
        for (uint32_t k = 0; k < 2u; k++)
            if (!s_shape[k].ok) fprintf(stderr, "[fxgpu] sprite shape %u: the game's corners (RSX address 0x%08X, %u a sprite) are not usable\n", k, s_shape[k].array, s_shape[k].per);
    }
    if (s.cleaned != l.cleaned || s.bad_view != l.bad_view || s.bad_results != l.bad_results || s.check_bad != l.check_bad)
        fprintf(stderr, "[fxgpu] numbers put right: %llu values, %llu views, %llu results; the check found %llu in %llu packets\n", D(cleaned), D(bad_view), D(bad_results),
                D(check_bad), D(checked));
#undef D
#undef E
    l = s; memcpy(lc, n, sizeof lc);
}

/* a frame of the effects begins: the view is in the manager */
/* the rows of pc_stats.h: what the last frame did */
static uint64_t* s_st[6];
static void stats_rows(void)
{
    static const char* const k[6][2] = {
        { "emitters on the graphics card", "particle emitters whose particles the graphics card moves and draws" },
        { "emitter updates", "particle emitters that had their turn, on either side" },
        { "emitter updates left out", "particle emitters that were not due in this frame" },
        { "emitters updated on the processor", "particle emitters the graphics card could not take" },
        { "new particles", "sent to the graphics card" }, { "emitters out of view", "moved only when it is their turn, not drawn" } };
    for (int i = 0; i < 6; i++) s_st[i] = pc_stat_slot("Effects", k[i][0], k[i][1], i ? PC_STAT_COUNT : PC_STAT_LEVEL);
}
static void stats_frame(void)
{
    static uint64_t was[6];
    pc_fx_stats m;
    pc_fx_stats_get(&m);
    const uint64_t v[6] = { s_slots_used, s_c.stepped, s_c.held, s_c.cpu + s_c.declined, m.births, m.hidden };
    pc_stat_set(s_st[0], v[0]);
    for (int i = 1; i < 6; i++) { pc_stat_add(s_st[i], v[i] - was[i]); was[i] = v[i]; }
}

static void hook_frame(ppu_context* c, ppu_hook_body body)
{
    go_on(s_was_frame, c, body);
    if (c->thread_id != 1) return;
    uint64_t stamp;
    memcpy(&stamp, vm_base + CLOCK + 0xE0u, 8);
    const int32_t now = (int32_t)R32(CLOCK + 4u);
    if (stamp == s_stamp && now == s_now && !s_published) return;                                /* (the next actor's of the same frame) */
    s_stamp = stamp;
    stats_frame();
    if (!s_published && s_slots_used) pc_fx_publish();                                            /* no view was drawn in between */
    s_published = 0;
    s_frame++;
    const int32_t by = now - s_now;
    if (by > 0 && by <= PER_S / 4) s_step = by;
    s_now = now;
    learn_corners();
    const uint8_t* S = vm_base + MANAGER + 0x90u;
    const uint32_t pic = R32(MANAGER + 0x1D0u);
    pc_fx_frame(S, S[0x7C] && gok(pic) ? vm_base + pic : NULL);
    if (s_slots_used)
        for (uint32_t i = 1; i <= RECS; i++) s_rec[i].slots = s_rec[i].visible = 0;
    for (int i = 0; s_slots_used && i < (int)PC_FX_SLOTS; i++) {
        slot_t* q = &s_slot[i];
        if (!q->used) continue;
        const uint32_t e = q->ea, h = R32(e + 0x108u);
        if (R32(e + 0x150u) != q->number || R32(e + 0x128u) != q->node || h < PC_FX_HANDLE || (h & 1023u) != (uint32_t)i) {
            slot_drop(i); s_c.swept++; continue;      /* the buffer is somebody else's by now */
        }
        pc_fx_view v;
        pc_fx_look(i, &v);
        q->visible = v.visible != 0;
        W32(e + 0xD0u, v.live);
        W32(e + 0x108u, pc_fx_handle(i));
        if (v.live) {
            for (uint32_t k = 0; k < 3u; k++) { WF(e + 4u * k, v.lo[k]); WF(e + 0xCu + 4u * k, v.hi[k]); }
            WF(e + 0x10Cu, v.near2); WF(e + 0x110u, v.far2);
        }
        if (q->rec && s_rec[q->rec].node == q->node) { s_rec[q->rec].slots = 1; s_rec[q->rec].visible |= q->visible; }
    }
    if (!(s_frame & 63u)) {
        for (int32_t i = 1; i <= (int32_t)RECS; i++) if (s_rec[i].node && s_frame - s_rec[i].seen > 256u) rec_drop(i);
        report();
    }
}

/* the emitters that hang on something, where it is drawn in this frame */
static void places(ppu_context* c)
{
    static ppu_context saved;                         /* the hooked call's registers. The game is only ever called with c itself: a call
                                                       * leaves its context in g_active_ctx, with a copy there the thread's next lwarx loop never ends */
    int have = 0;
    for (int i = 0; i < (int)PC_FX_SLOTS; i++) {
        const slot_t* q = &s_slot[i];
        if (!q->used || !q->visible) continue;
        const uint32_t owner = R32(q->node + 0x34u);
        if (!gok(owner) || R32(q->ea + 0x128u) != q->node || !R32(owner + 0x180u)) continue;
        mat m;
        if (!pcb_drawn_matrix(R32(owner + 0x180u), (int32_t)R32(owner + 0x184u), m.m)) {
            if (!have) { saved = *c; have = 1; }
            if (!space_of(c, owner, &m)) continue;
        }
        float lm[3][4];
        to_rows(lm, &m);
        pc_fx_place(i, lm);
        s_c.places++;
    }
    if (have) *c = saved;
}
static void hook_view(ppu_context* c, ppu_hook_body body)
{
    if (c->thread_id == 1 && !s_published) {
        s_published = 1;
        if (s_slots_used) { places(c); pc_fx_publish(); }
    }
    go_on(s_was_view, c, body);
}

void pc_fx_install(void)
{
    static int done;
    if (done) return;
    done = 1;
    static const char kWhat[] = "particles are moved and drawn by the graphics card";
    const char* e = getenv("PS3_PC_FXGPU");
    if (e && *e && atoi(e) == 0) { pc_switch_add("PS3_PC_FXGPU", "Effects", kWhat, 0, NULL); fprintf(stderr, "[fxgpu] PS3_PC_FXGPU=0: the particles stay on the CPU\n"); return; }
    if ((e = getenv("PS3_PC_FXGPU_RATE")) && *e) s_rate = atoi(e) != 0;
    if ((e = getenv("PS3_PC_FXGPU_EVEN")) && *e) s_even = atoi(e) != 0;
    if ((e = getenv("PS3_PC_FXGPU_LOG")) && *e) s_log = (uint32_t)strtoul(e, NULL, 16);
    if ((e = getenv("PS3_PC_FXGPU_WATCH")) && *e) s_watch = atoi(e) != 0;
    static const struct { uint32_t at; ppu_hook_fn fn; ppu_hook_fn* was; const char* what; } H[] = {
        { 0x002BE9E8u, hook_frame, &s_was_frame, "a frame of the effects" }, { 0x002C31F0u, hook_step, &s_was_step, "a node's step" },
        { 0x002C7068u, hook_update, &s_was_update, "an emitter's update" },  { 0x002C4DA8u, hook_idle, &s_was_idle, "an emitter while the world stands" },
        { 0x002C3C74u, hook_free, &s_was_free, "an emitter's end" },         { 0x0047D664u, hook_view, &s_was_view, "a view's draws" },
    };
    const int n = (int)(sizeof H / sizeof H[0]);
    for (int i = 0; i < n; i++)
        if (!ppu_hook_exists(H[i].at)) { fprintf(stderr, "[fxgpu] this lift has no hook slot 0x%08X (%s): the particles stay on the CPU\n", H[i].at, H[i].what); return; }
    if (!pc_fx_start()) return;
    pc_switch_add("PS3_PC_FXGPU", "Effects", kWhat, 1, NULL);
    stats_rows();
    for (int32_t i = (int32_t)RECS; i >= 1; i--) { s_rec[i].next = s_rec_free; s_rec_free = i; }
    for (int i = 0; i < n; i++) { *H[i].was = ppu_hook_get(H[i].at); ppu_hook_set(H[i].at, H[i].fn); }
    fprintf(stderr, "[fxgpu] on: particles live on the GPU, their emitters have their turns %s (PS3_PC_FXGPU, _RATE, _CHECK)\n", s_rate ? "at the world's rate" : "in every frame");
}
